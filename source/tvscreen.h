/* tvscreen.h - what the TV shows, as text rows, from a state (no hardware here: tested on Linux).
   The rows carry colour codes that tvdraw.c understands (local/PLAN-crt-video.md, sections 5 and 6). */
#ifndef TVSCREEN_H
#define TVSCREEN_H

/* colours: bars and bands (background set, text white), text colours on black */
#define C_TITLE      "\x1b[108m\x1b[37;1m"     /* white on dark mint */
#define C_KEY        "\x1b[109m\x1b[37;1m"     /* white on dark green */
#define C_ACT        C_KEY
#define C_NOTICE     "\x1b[110m\x1b[30m"       /* black on light grey (200,200,200): the update notice */
#define C_LABEL      "\x1b[40m\x1b[36;1m"      /* bright cyan (also FTP) */
#define C_FTP        C_LABEL
#define C_VALUE      "\x1b[40m\x1b[37;1m"      /* bright white */
#define C_DIM        "\x1b[40m\x1b[37m"        /* grey */
#define C_GOOD       "\x1b[40m\x1b[32;1m"      /* mint (also SMB) */
#define C_SMB        C_GOOD
#define C_SSH        "\x1b[40m\x1b[35;1m"      /* bright magenta */
#define C_WARN       "\x1b[40m\x1b[112m"       /* ORANGE text (224,96,0) on black */
#define C_WARNBAR    "\x1b[37;1m\x1b[111m"     /* white on orange: warning band, warning box */
#define C_ERRBAR     "\x1b[41m\x1b[37;1m"      /* white on red: error band, error box */
#define C_MARK_WARN  C_WARN                    /* the > of a warning entry */
#define C_MARK_ERR   "\x1b[40m\x1b[31;1m"      /* the > of an error entry: bright red text */
#define C_FRAME_ERR  C_ERRBAR
#define C_FRAME_WARN C_WARNBAR
#define C_SQ_SMB     "\x1b[30m\x1b[102m"       /* number squares: black digit on the protocol colour */
#define C_SQ_FTP     "\x1b[30m\x1b[106m"
#define C_SQ_SSH     "\x1b[30m\x1b[105m"
#define C_RESET      "\x1b[40m\x1b[37m"

#define TV_UP   "\x01"                         /* the two triangle glyphs of the title bar */
#define TV_DOWN "\x02"

#ifndef TV_MAX_ROWS
#define TV_MAX_ROWS     48
#endif
#define TV_ROW_BYTES    512
#define TV_MAX_FOLDERS  16
#define TV_MENU_MAX     32

enum { TV_PAGE_MAIN, TV_PAGE_STATUS, TV_PAGE_LOG };
enum { TV_KEY_OTHER, TV_KEY_X, TV_KEY_B, TV_KEY_A, TV_KEY_Z };
enum { TV_CONF_NOCARD, TV_CONF_LOADED, TV_CONF_FIRST, TV_CONF_RESTORED };      /* where the settings came from */

/* the two prefix bytes of a log ring entry (5.1) */
enum { TV_LV_INFO = 1, TV_LV_WARN = 2, TV_LV_ERR = 3 };
#define TV_CL_NONE 0x04                        /* client byte: a system line; else tv_client_byte() */
#define TV_LOG_STAMP 0x08                      /* followed by a LOG_STAMP_LEN byte timestamp before the subject */
#define TV_PROTO_SMB 1
#define TV_PROTO_FTP 2
#define TV_PROTO_SSH 3

typedef enum { TV_DEV_READY, TV_DEV_DIM, TV_DEV_WARN, TV_DEV_READING, TV_DEV_COUNT } tv_device_state;
typedef enum { TV_DISC_HIDDEN, TV_DISC_IDLE, TV_DISC_QUEUED, TV_DISC_CHECKING } tv_disc_check;

typedef struct {
	const char *name; int busy;
	long long free_bytes;                      /* -1 unknown */
	const char *note;                          /* cartridge game name or NULL */
	unsigned rom_read, rom_total;               /* bytes from an active GBA ROM read */
	int unformatted;                           /* a card that cannot be mounted */
	const char *fs;                            /* unformatted: the filesystem found on it ("NTFS"), "" none at all, NULL not known */
	long long total_bytes;                     /* the size of the card, -1 unknown */
	int blocks;                                /* a memory card: its size in blocks (59 .. 2043), else 0; free_bytes is then the free blocks * 8192 */
	int start;                                 /* the card gcremote was started from (it holds config.ini, the SSH key and the backups): a `*` after its name */
	tv_device_state state;
} tv_folder;
typedef struct {
	const char *label, *short_label, *text;
	int on, changed;
	const char *key, *help, *effects, *notice;
} tv_menu_item;

enum { TV_KB_LOWER, TV_KB_UPPER, TV_KB_SYMBOLS, TV_KB_IP };
const char *tv_keyboard_row(int layout, int row);
typedef struct { int automatic, negative, hours, minutes, summer, row; } tv_zone;
void tv_zone_step(tv_zone *zone, int dir);

typedef struct {
	int cols, rows;                            /* the grid of tv_geometry */
	const char *version, *build_mark, *git_hash;   /* "0.1", "" or "+", "a1b2c3d" */
	int page;                                  /* TV_PAGE_* */
	int net_ready; const char *status;
	const char *ip, *host; int dhcp, netbios, smb, ftp, ssh, ssh_state;
	int nfolders; tv_folder folders[TV_MAX_FOLDERS];
	int ftp_n, ftp_max, ssh_n, ssh_max, smb_n, smb_max;
	unsigned up_rate, down_rate;               /* bytes per second sent / received over the last second */
	const char *log;                           /* whole log, oldest first, '\n' between entries, two prefix bytes each */
	int back;                                  /* entries scrolled back on the log page */
	int err_new, warn_new, blink;              /* the box behind X:status (5.8) */
	/* update */
	const char *update_tag;                    /* NULL = no update offered */
	int update_hidden, update_ask;
	int update_mode, update_check, update_newer; const char *update_latest;
	/* status page */
	unsigned uptime_s; const char *net_adapter, *gateway;
	const char *save_note; int saves_writing; unsigned err_count, warn_count;
	const char *last_err, *last_warn;          /* the text of the last error / warning (NULL = none since start or since Z cleared them) and the uptime in seconds when it was said */
	unsigned last_err_s, last_warn_s;
	const char *launch_path;                   /* what gcremote was started with, e.g. flippy:/Apps/gcremote-next.dol */
	int conf_src; const char *conf_card;
	int top;                                   /* status page: rows scrolled */
	tv_disc_check disc_check;
	/* settings page */
	int menu_open, menu_sel, menu_top, menu_n, menu_restart;      /* menu_restart: saving the changes made now restarts gcremote (a changed setting that is not live) */ tv_menu_item menu[TV_MENU_MAX]; const char *menu_msg;
	const char *ssh_key, *data_path;
	int keyboard_open, keyboard_layout, keyboard_row, keyboard_col, keyboard_secret, keyboard_show;
	const char *keyboard_title, *keyboard_text, *keyboard_msg;
	const tv_zone *zone;
	/* leave overlay */
	int xfers_active, hold_ms, leave_open, leave_cancelled;
	int xfer_percent;                          /* -1 if no overall progress is known */
	unsigned save_kinds;
} tv_state;

typedef struct {
	int n;                                     /* rows filled */
	int log_rows;                              /* log rows of the page (for the page step) */
	int back;                                  /* st->back clamped to what the log holds */
	int status_rows, status_total;             /* status page: rows shown, rows in all (0 when it is not drawn) */
	int menu_rows, menu_total;                 /* settings page */
	int menu_sel0;                             /* settings page: the body row (counted without blank rows) of the first row the cursor can stop on */
	char row[TV_MAX_ROWS][TV_ROW_BYTES];       /* colour codes included, exactly cols visible characters at most */
} tv_screen;

void tv_layout(const tv_state *st, tv_screen *out);

/* ---- pure helpers (tested) ---- */
void tv_fmt_rate(char *out, unsigned long long rate, int spaced);    /* bytes per second: "880KB/s", spaced "880 KB/s" (1 KB = 1024 bytes); out at least 12 bytes */
void tv_fmt_uptime(char *out, unsigned secs);                        /* "3d 03:12:09" or "1:01:01"; out at least 16 */
void tv_fmt_size(char out[24], long long bytes);                     /* "830 MB", "12.4 GB", "" when unknown */
const char *tv_adapter_name(const char *ifname);
int tv_service(const char *line, int *tag_len);                      /* 0 system, TV_PROTO_*; tag_len = bytes of "TAG: " */
int tv_client_byte(int proto, int num);                              /* proto 1..3, num 1..4 */
int tv_client_decode(int byte, int *proto, int *num);                /* 1 when it names a client */
int tv_page_key(int page, int key);
int tv_clear_key(int page, int key);                                 /* 1 when this key clears the last error and warning (Z on the status page) */                                  /* the new page for TV_KEY_X / TV_KEY_B */
void tv_title_row(char *out, size_t n, const tv_state *st, int w);

/* the blinking box (5.8): one phase per half second, and a redraw exactly when the phase changes (or something is dirty), so the box blinks at 1 Hz and not at the 500 ms timer's
 * own, slightly longer period. `last_phase` starts at -1. */
int tv_blink_phase(unsigned now_ms);
int tv_redraw_due(int dirty, unsigned now_ms, int *last_phase);

/* what the screen shows: the settings page covers everything, the Leave overlay is a full page below 64 columns by 24 rows and a box over the page above, else the page.
 * tv_status_visible: the status page is really on the screen (the unseen errors and warnings count as seen only then). */
enum { TV_SCR_PAGE, TV_SCR_MENU, TV_SCR_LEAVE_PAGE };
int tv_screen_kind(int menu_open, int leave_open, int cols, int rows);
int tv_status_visible(int page, int menu_open, int leave_open, int cols, int rows);

/* who owns the buttons of one frame (5.9, 7.2): the Leave overlay owns every button, also the one that closes it; else the settings page, also the press that opens it (Y)
 * and the one that closes it; else the pages. Decided from the state at the START of the frame, so the press that closes an overlay or page never also does its normal job. */
enum { TV_OWN_PAGE, TV_OWN_MENU, TV_OWN_LEAVE };
int tv_key_owner(int leave_open, int menu_open, int y_down);

enum { TV_UPD_MAIN, TV_UPD_ROW, TV_UPD_MENU, TV_UPD_OTHER };
enum { TV_UPD_PASS, TV_UPD_CONSUMED, TV_UPD_INSTALL };
int tv_update_key(int *ask, int *hidden, int offer, int where, int key);
/* The update offer appears or goes away while the settings page is open: the Install row is added above or taken away, so the cursor (pos counts the rows you can stop on, the
 * Install row first) moves with its item and does not slide onto another one; the ask of the Install row is reset, so the first A on it must be a new press. */
void tv_menu_offer_sync(int *pos, int *ask, int had_offer, int has_offer);
/* Whether the NetBIOS name service counts as on for the SMB row and the status page: configured, and not known to have failed to open port 137 (state: 0 not tried yet,
 * 1 running, -1 port not available). */
int tv_netbios_on(int configured, int state);
/* When the free space of a card is read again (a background read, never on the main thread): never while the card is busy with a transfer or a save write; the first time right
 * after it was mounted (have = 0); when something was written, deleted or formatted since the last read (dirty); else every period_ms while idle. */
int tv_free_refresh_due(int busy, int have, int dirty, unsigned now_ms, unsigned last_ms, unsigned period_ms);

/* the screen margin setting (7.1): TV_MARGIN_AUTO (-1, written `auto` in config.ini) = per video mode (1 percent in 480p / 576p, 5 percent in the interlaced and 240p / 288p modes), else a
 * number 0..15 that overrides every mode. tv_margin_parse: the value of the config key (`auto` or a number 0..15), `cur` when it is neither (a bad value changes nothing). tv_margin_a: what
 * A does on the settings row, auto, 0, 1, 5, 10, 15 and round (a number between two of them goes to the next one up). tv_margin_step: Left (-1) and Right (+1) move by one through
 * auto, 0, 1 .. 15 and stop at the ends. tv_margin_text: "Auto" or "10%" (pct, as the menu shows it) / "auto" or "10" (the config file). */
#ifndef TV_MARGIN_AUTO
#define TV_MARGIN_AUTO (-1)
#endif
int tv_margin_parse(const char *v, int cur);
int tv_margin_a(int cur);
int tv_margin_step(int cur, int dir);
void tv_margin_text(char *out, size_t n, int v, int pct);
int tv_menu_top(int sel_row, int top, int rows_shown, int total);    /* the smallest scroll that keeps the cursor row visible */

/* the transfers that count for the Leave overlay, the remote exits and the update: a transfer counts while it moved data in the last TV_XFER_WINDOW_MS. `last[i]` is the stamp
 * (milliseconds, never 0) of the last data of slot i, 0 for a free slot; the difference is taken wrap safe. */
#define TV_XFER_WINDOW_MS 30000
int tv_xfers_active(const unsigned *last, int n, unsigned now_ms, unsigned window_ms);

/* the one line of the TV when an install or a restart is asked while a transfer runs (it is shown for 5 seconds, nothing is done) */
#define TV_NOTICE_BUSY      "Transfers or saves running, try again later"
#define TV_NOTICE_MS        5000

#define TV_LEAVE_HOLD_MS 5000
enum { TV_SAVE_MCA, TV_SAVE_MCB, TV_SAVE_GB, TV_SAVE_GBA, TV_SAVE_VIRTUAL, TV_SAVE_COUNT };
typedef enum { TV_LEAVE_NOW, TV_LEAVE_ASK, TV_LEAVE_HOLD, TV_LEAVE_GO } tv_leave_state;
tv_leave_state tv_leave_step(int held_ms, int xfers, int saves);
int tv_leave_secs(int held_ms);
int tv_leave_cells(int held_ms, int width);
void tv_leave_counts(char *out, int n, int xfers, int saves, int with_running);
void tv_busy_text(char *out, int n, int xfers, int saves);

/* The opening START press is not counted. Release resets the hold; B cancels waiting. */
typedef struct { int open, armed; unsigned since; } tv_leave_ctx;
enum { TV_LK_NONE, TV_LK_EXIT, TV_LK_EXIT_FORCE, TV_LK_REDRAW };
int tv_leave_key(tv_leave_ctx *lk, int start_down, int back_down, int start_held, unsigned now_ms, int xfers, int saves);

/* scrolling: held keys in, lines to move out; repeat and the C-stick speed live here */
typedef struct { int up, down, left, right, stick_y, stick_x; } tv_input;
typedef struct { int back; unsigned seen, last_key, next_rep; int prev_up, prev_down, prev_left, prev_right, prev_stick; } tv_scroll;
int tv_scroll_keys(tv_scroll *sc, const tv_input *in, unsigned now_ms, int page);   /* 1 when back changed */
void tv_scroll_follow(tv_scroll *sc, unsigned total_lines, unsigned now_ms);
unsigned tv_count_lines(const char *text);
/* The ring copy of the log may start in the middle of an entry once the ring has wrapped: the offset of the first whole entry (an entry is a level byte 1..3, a client byte, the
 * text and its newline; control characters never occur in the text), len when there is none. */
unsigned tv_log_start(const char *log, unsigned len);

#endif
