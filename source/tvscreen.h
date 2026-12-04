/* tvscreen.h - what the TV shows, as text rows, from a state (no hardware here: tested on Linux) */
#ifndef TVSCREEN_H
#define TVSCREEN_H

#define C_TITLE   "\x1b[44m\x1b[37;1m"     /* white on blue */
#define C_LABEL   "\x1b[40m\x1b[36;1m"     /* bright cyan */
#define C_VALUE   "\x1b[40m\x1b[37;1m"     /* bright white */
#define C_DIM     "\x1b[40m\x1b[37m"       /* grey */
#define C_GOOD    "\x1b[40m\x1b[32;1m"     /* bright green */
#define C_WARN    "\x1b[40m\x1b[33;1m"     /* bright yellow */
#define C_RESET   "\x1b[40m\x1b[37m"

#define TV_MAX_ROWS     40
#define TV_ROW_BYTES    512
#define TV_MAX_FOLDERS  16
#define TV_MENU_MAX     16

typedef struct { const char *name; int busy; } tv_folder;
typedef struct { const char *label; int on, changed; } tv_menu_item;

typedef struct {
	int cols, rows;                       /* CON_GetMetrics */
	const char *version, *build;
	int net_ready; const char *status;    /* server_ready, status_text */
	const char *ip, *host; int dhcp, netbios, smb, ftp, ssh, ssh_state;
	int nfolders; tv_folder folders[TV_MAX_FOLDERS];
	int ftp_n, ftp_max, ssh_n, ssh_max, smb_n;
	const char *save_note;                /* NULL or "" = none */
	const char *update_tag;               /* NULL = not shown */
	const char *log;                      /* whole log, oldest first, '\n' between lines */
	int back;                             /* lines scrolled back, 0 = newest */
	int menu_open, menu_pos, menu_n; tv_menu_item menu[TV_MENU_MAX]; const char *menu_msg;
	const char *ssh_key;
} tv_state;

typedef struct {
	int n;                                /* rows filled, 0..rows-1 (the last row is never used) */
	int log_rows;                         /* rows the activity got (for the page step) */
	int back;                             /* st->back clamped to what the log holds */
	char row[TV_MAX_ROWS][TV_ROW_BYTES];  /* colour codes included, cut at cols - 1 visible chars */
} tv_screen;

void tv_layout(const tv_state *st, tv_screen *out);

/* scrolling: held keys in, lines to move out; repeat and the C-stick speed live here */
typedef struct { int up, down, left, right, stick_y; } tv_input;
typedef struct { int back; unsigned seen, last_key, next_rep; int prev_up, prev_down, prev_left, prev_right, prev_stick; } tv_scroll;
int tv_scroll_keys(tv_scroll *sc, const tv_input *in, unsigned now_ms, int page);   /* 1 when back changed */
void tv_scroll_follow(tv_scroll *sc, unsigned total_lines, unsigned now_ms);
unsigned tv_count_lines(const char *text);

#endif
