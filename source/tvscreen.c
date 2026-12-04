/* tvscreen.c - the TV screen as rows of text; see tvscreen.h. Plain C: no console, no globals. */
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include "tvscreen.h"

#define TEXT_BYTES 1024
#define LABEL_W    11                  /* width of " Folders   " */

/* Formats one row, cuts it at cols - 1 visible characters (colour codes are not counted) and stores it. */
static void put(tv_screen *o, int rows, int cols, const char *colour, const char *fmt, ...)
{
	if (o->n >= rows - 1 || o->n >= TV_MAX_ROWS) return;        /* the last row is never used */
	char text[TEXT_BYTES];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);
	int seen = 0;
	for (char *p = text; *p; p++) {
		if (*p == 0x1b) {
			while (p[1] && !((p[1] >= 'A' && p[1] <= 'Z') || (p[1] >= 'a' && p[1] <= 'z'))) p++;
			if (p[1]) p++;
			continue;
		}
		if (++seen > cols - 1) { *p = 0; break; }
	}
	char *row = o->row[o->n++];
	size_t cl = strlen(colour), tl = strlen(text);
	if (cl > TV_ROW_BYTES - 1) cl = TV_ROW_BYTES - 1;
	if (tl > TV_ROW_BYTES - 1 - cl) tl = TV_ROW_BYTES - 1 - cl;
	memcpy(row, colour, cl);
	memcpy(row + cl, text, tl);
	row[cl + tl] = 0;
}

static void add(char *buf, size_t size, const char *s)
{
	size_t l = strlen(buf);
	if (l < size - 1) snprintf(buf + l, size - l, "%s", s);
}

unsigned tv_count_lines(const char *text)
{
	if (!text) return 0;
	size_t len = strlen(text);
	while (len && text[len - 1] == '\n') len--;
	if (!len) return 0;
	unsigned n = 1;
	for (size_t i = 0; i < len; i++) if (text[i] == '\n') n++;
	return n;
}

static void title(const tv_state *st, tv_screen *o, int rows, int cols)
{
	const char *right = "Y: settings  START: back to the loader ";
	char left[80];
	snprintf(left, sizeof(left), " gcremote %s", st->version);
	int room = cols - 1 - (int)strlen(left);
	if (room >= (int)strlen(right)) put(o, rows, cols, C_TITLE, "%s%*s", left, room, right);
	else put(o, rows, cols, C_TITLE, "%s", left);
}

static void settings(const tv_state *st, tv_screen *o, int rows, int cols)
{
	put(o, rows, cols, C_TITLE, " Settings   D-pad, A: change, START: save and restart, B: back");
	put(o, rows, cols, "", "");
	int n = st->menu_n > TV_MENU_MAX ? TV_MENU_MAX : st->menu_n;
	for (int i = 0; i <= n; i++) {
		const char *mark = i == st->menu_pos ? C_TITLE ">" : " ";
		if (i == n) put(o, rows, cols, C_VALUE, "%s Save and restart", mark);
		else put(o, rows, cols, C_LABEL, "%s %-36s %s%s", mark, st->menu[i].label, st->menu[i].on ? C_GOOD "on" : C_DIM "off",
		         st->menu[i].changed ? C_WARN "  (changed)" : "");
	}
	put(o, rows, cols, "", "");
	put(o, rows, cols, C_LABEL, " Version   " C_VALUE "%s" C_DIM "  (build %s)", st->version, st->build);
	put(o, rows, cols, C_LABEL, " SSH key   " C_DIM "%s", st->ssh ? (st->ssh_key ? st->ssh_key : "") : "SSH is off");
	put(o, rows, cols, "", "");
	if (st->menu_msg && st->menu_msg[0]) put(o, rows, cols, C_WARN, " %s", st->menu_msg);
}

static void connect_row(const tv_state *st, tv_screen *o, int rows, int cols)
{
	if (!st->net_ready) {
		put(o, rows, cols, C_LABEL, " Network   " C_WARN "%s", st->status ? st->status : "");
		return;
	}
	char buf[TEXT_BYTES] = "", piece[300];
	int pieces = 0;
	if (st->smb) {
		snprintf(piece, sizeof(piece), C_VALUE "\\\\%s\\gamecube", st->netbios ? st->host : st->ip);
		add(buf, sizeof(buf), piece);
		pieces++;
	}
	if ((st->ftp || st->ssh) && !(st->smb && !st->netbios)) {
		if (pieces) add(buf, sizeof(buf), "   ");
		snprintf(piece, sizeof(piece), C_VALUE "%s", st->ip);
		add(buf, sizeof(buf), piece);
		pieces++;
	}
	if (!pieces) {
		snprintf(piece, sizeof(piece), C_VALUE "%s", st->ip);
		add(buf, sizeof(buf), piece);
	}
	add(buf, sizeof(buf), st->dhcp ? C_DIM " (DHCP)" : C_DIM " (fixed)");
	if (!st->ftp && !st->ssh && !st->smb) add(buf, sizeof(buf), C_WARN "   all services are off (Y: settings)");
	put(o, rows, cols, C_LABEL, " Connect   %s", buf);
}

static void folders_rows(const tv_state *st, tv_screen *o, int rows, int cols)
{
	int avail = cols - 1 - LABEL_W;
	int n = st->nfolders > TV_MAX_FOLDERS ? TV_MAX_FOLDERS : st->nfolders;
	if (n <= 0) { put(o, rows, cols, C_LABEL, " Folders   " C_DIM "none"); return; }
	char buf[TEXT_BYTES] = "";
	int used = 0, line = 0, i;
	for (i = 0; i < n; i++) {
		char vis[160];
		snprintf(vis, sizeof(vis), st->folders[i].busy ? "%s (busy)" : "%s", st->folders[i].name);
		int len = (int)strlen(vis), after = used + (used ? 2 : 0) + len;
		if (line == 1) {                                       /* the last row: leave room for "+N more" */
			int left = n - i - 1;
			char more[24];
			snprintf(more, sizeof(more), "+%d more", left);
			if (left > 0 && after + 2 + (int)strlen(more) > avail) after = avail + 1;
			else if (left == 0 && after > avail) after = avail + 1;
		}
		if (used && after > avail) {
			if (line == 1) break;
			put(o, rows, cols, C_LABEL, line ? "           %s" : " Folders   %s", buf);
			buf[0] = 0; used = 0; line++;
			i--;
			continue;
		}
		if (used) add(buf, sizeof(buf), "  ");
		add(buf, sizeof(buf), st->folders[i].busy ? C_WARN : C_GOOD);
		add(buf, sizeof(buf), vis);
		used = after;
	}
	if (i < n) {
		char more[48];
		snprintf(more, sizeof(more), "%s" C_DIM "+%d more", used ? "  " : "", n - i);
		add(buf, sizeof(buf), more);
	}
	put(o, rows, cols, C_LABEL, line ? "           %s" : " Folders   %s", buf);
}

static void clients_row(const tv_state *st, tv_screen *o, int rows, int cols)
{
	char buf[TEXT_BYTES] = "", piece[80];
	int any = 0;
	if (st->ftp_n) {
		snprintf(piece, sizeof(piece), C_VALUE "FTP %d%s", st->ftp_n, st->ftp_n >= st->ftp_max ? C_WARN " (full)" : "");
		add(buf, sizeof(buf), piece); any++;
	}
	if (st->ssh_n) {
		snprintf(piece, sizeof(piece), "%s" C_VALUE "SSH %d%s", any ? "   " : "", st->ssh_n, st->ssh_n >= st->ssh_max ? C_WARN " (full)" : "");
		add(buf, sizeof(buf), piece); any++;
	}
	if (st->smb_n) {
		snprintf(piece, sizeof(piece), "%s" C_VALUE "SMB %d", any ? "   " : "", st->smb_n);
		add(buf, sizeof(buf), piece); any++;
	}
	if (!any) add(buf, sizeof(buf), C_DIM "none");
	put(o, rows, cols, C_LABEL, " Clients   %s", buf);
}

static void main_page(const tv_state *st, tv_screen *o, int rows, int cols)
{
	if (st->save_note && st->save_note[0]) put(o, rows, cols, C_WARN, " Unfinished save write: %s, see the log", st->save_note);
	if (st->update_tag) put(o, rows, cols, C_WARN, " Update %s is ready: A installs it, B hides it", st->update_tag);
	if (st->ssh && st->ssh_state < 0) put(o, rows, cols, C_WARN, " SSH could not start (see the log)");
	connect_row(st, o, rows, cols);
	folders_rows(st, o, rows, cols);
	if (st->net_ready) clients_row(st, o, rows, cols);
}

void tv_layout(const tv_state *st, tv_screen *o)
{
	int rows = st->rows > TV_MAX_ROWS + 1 ? TV_MAX_ROWS + 1 : st->rows;
	int cols = st->cols > 200 ? 200 : st->cols;
	o->n = 0; o->log_rows = 0; o->back = 0;
	title(st, o, rows, cols);
	if (st->menu_open) { settings(st, o, rows, cols); return; }
	main_page(st, o, rows, cols);

	unsigned total = tv_count_lines(st->log);
	int log_rows = rows - 1 - o->n - 1;                       /* minus the separator */
	if (log_rows < 0) log_rows = 0;
	int back = st->back < 0 ? 0 : st->back;
	int maxback = (int)total > log_rows ? (int)total - log_rows : 0;
	if (back > maxback) back = maxback;
	char sep[160];
	if (back) snprintf(sep, sizeof(sep), " Activity, %d lines back (D-pad down: newer) ", back);
	else snprintf(sep, sizeof(sep), " Activity ");
	char line[TEXT_BYTES];
	int dashes = cols - 1 - (int)strlen(sep);
	snprintf(line, sizeof(line), "%s", sep);
	for (int i = 0; i < dashes && strlen(line) < sizeof(line) - 1; i++) strcat(line, "-");
	put(o, rows, cols, C_DIM, "%s", line);
	o->log_rows = log_rows;
	o->back = back;

	int end = (int)total - back, start = end - log_rows;
	if (start < 0) start = 0;
	const char *p = st->log ? st->log : "";
	int idx = 0;
	while (*p && idx < end) {
		const char *nl = strchr(p, '\n');
		size_t len = nl ? (size_t)(nl - p) : strlen(p);
		if (idx >= start) {
			char text[TEXT_BYTES - 2];
			if (len > sizeof(text) - 1) len = sizeof(text) - 1;
			memcpy(text, p, len);
			text[len] = 0;
			for (size_t i = 0; i < len; i++)                    /* log text can come from the network (a user name): no escape sequence may reach the console */
				if ((unsigned char)text[i] == '\t') text[i] = ' ';
				else if ((unsigned char)text[i] < 0x20 || (unsigned char)text[i] == 0x7f) text[i] = '?';
			put(o, rows, cols, C_RESET, " %s", text);
		}
		idx++;
		if (!nl) break;
		p = nl + 1;
	}
}

/* ---------- scrolling ---------- */

int tv_scroll_keys(tv_scroll *sc, const tv_input *in, unsigned now, int page)
{
	int old = sc->back, move = 0;
	if (page < 1) page = 1;
	int pu = in->up && !sc->prev_up, pd = in->down && !sc->prev_down;
	if (pu || pd) { move += pu ? 1 : -1; sc->next_rep = now + 400; sc->last_key = now; }
	else if ((in->up || in->down) && !(in->up && in->down) && (int)(now - sc->next_rep) >= 0) {
		move += in->up ? 1 : -1; sc->next_rep = now + 80; sc->last_key = now;
	}
	if (in->left && !sc->prev_left) { move += page; sc->last_key = now; }
	if (in->right && !sc->prev_right) { move -= page; sc->last_key = now; }
	int sy = in->stick_y > 40 ? 1 : in->stick_y < -40 ? -1 : 0;
	if (sy) {
		int fast = in->stick_y > 90 || in->stick_y < -90;
		if (!sc->prev_stick || (int)(now - sc->next_rep) >= 0) {
			move += sy; sc->last_key = now; sc->next_rep = now + (fast ? 40 : 150);
		}
	}
	sc->prev_up = in->up; sc->prev_down = in->down; sc->prev_left = in->left; sc->prev_right = in->right;
	sc->prev_stick = sy != 0;
	sc->back += move;
	if (sc->back < 0) sc->back = 0;
	return sc->back != old;
}

void tv_scroll_follow(tv_scroll *sc, unsigned total, unsigned now)
{
	if (sc->back > 0 && total > sc->seen) sc->back += (int)(total - sc->seen);
	if (sc->back > 0 && now - sc->last_key > 60000) sc->back = 0;
	sc->seen = total;
}
