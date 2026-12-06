/* tvscreen.c - the TV screen as rows of text; see tvscreen.h and local/PLAN-crt-video.md (sections 5 to 5.9, 7.2).
   Plain C: no console, no globals, no allocation. Every row is at most `cols` visible characters. */
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdarg.h>
#include "logfmt.h"
#include "tvscreen.h"

/* rows are cut to the width on purpose: a truncated snprintf here is the normal case, not a bug */
#pragma GCC diagnostic ignored "-Wformat-truncation"

#define TEXT_BYTES  1024
#define LABEL_W     8                  /* "Devices " on the main page */
#define LABEL_WS    9                  /* "Services " on the status page */
#define LOG_MIN     4

/* ---------- small pure helpers ---------- */

void tv_fmt_rate(char *out, unsigned long long rate, int spaced)
{
	unsigned long long bits = rate * 8, U = 1000, n = 0;      /* the network in bits per second, 1 kbps = 1000 bits */
	if (bits > 999000000000ULL) bits = 999000000000ULL;
	int u;
	for (u = 0; u < 3; u++) {
		n = (bits * 10 + U / 2) / U;                      /* tenths of the unit */
		if (n < 9950 || u == 2) break;
		U *= 1000;
	}
	static const char *const unit[3] = { "kbps", "Mbps", "Gbps" };
	const char *sp = spaced ? " " : "";
	if (u > 2) u = 2;
	if (n == 0) snprintf(out, 12, "0%s%s", sp, "kbps");
	else if (n < 100) snprintf(out, 12, "%u.%u%s%s", (unsigned)(n / 10), (unsigned)(n % 10), sp, unit[u]);
	else if (n < 1000) snprintf(out, 12, "%u%s%s", (unsigned)((bits + U / 2) / U), sp, unit[u]);
	else snprintf(out, 12, "%u%s%s", (unsigned)((bits + 5 * U) / (10 * U) * 10), sp, unit[u]);
}

int tv_margin_parse(const char *v, int cur)
{
	if (!v) return cur;
	while (*v == ' ' || *v == '\t') v++;
	if (*v >= '0' && *v <= '9') { int n = atoi(v); if (n <= 15) return n; }
	return cur;
}

int tv_margin_a(int cur)
{
	static const int cycle[] = { 0, 1, 5, 10, 15 };
	for (int i = 0; i < 5; i++) if (cycle[i] > cur) return cycle[i];
	return 0;
}

int tv_margin_step(int cur, int dir)
{
	int v = cur + (dir < 0 ? -1 : dir > 0 ? 1 : 0);
	return v < 0 ? 0 : v > 15 ? 15 : v;
}

void tv_margin_text(char *out, size_t n, int v, int pct)
{
	if (v < 0) snprintf(out, n, pct ? "Auto" : "auto");
	else snprintf(out, n, pct ? "%d%%" : "%d", v);
}

void tv_fmt_uptime(char *out, unsigned secs)
{
	unsigned d = secs / 86400, h = secs / 3600 % 24, m = secs / 60 % 60, s = secs % 60;
	if (d) snprintf(out, 16, "%ud %02u:%02u:%02u", d, h, m, s);
	else snprintf(out, 16, "%u:%02u:%02u", h, m, s);
}

void tv_fmt_size(char out[24], long long bytes)
{
	if (bytes < 0) out[0] = 0;
	else fmt_size(out, (unsigned long long)bytes);
}

const char *tv_adapter_name(const char *n)
{
	static const char *const w6[4] = { "W6x00 (serial port 1)", "W6x00 (serial port 2)", "W6x00 (slot A)", "W6x00 (slot B)" };
	static const char *const w5[4] = { "W5500 (serial port 1)", "W5500 (serial port 2)", "W5500 (slot A)", "W5500 (slot B)" };
	static const char *const en[4] = { "ENC28J60 (serial port 1)", "ENC28J60 (serial port 2)", "ENC28J60 (slot A)", "ENC28J60 (slot B)" };
	if (!n || !n[0] || !n[1]) return "Network adapter";
	if (n[0] == 'e' && n[1] == 'n') return "Broadband Adapter";
	int k = n[1] == '1' ? 0 : n[1] == '2' ? 1 : n[1] == 'A' ? 2 : n[1] == 'B' ? 3 : -1;
	if (k < 0) return "Network adapter";
	if (n[0] == 'w') return w6[k];
	if (n[0] == 'W') return w5[k];
	if (n[0] == 'E') return en[k];
	return "Network adapter";
}

int tv_service(const char *line, int *tag_len)
{
	static const struct { const char *tag; int proto; } tags[] = {
		{ "SMB", TV_PROTO_SMB }, { "FTP", TV_PROTO_FTP }, { "SSH", TV_PROTO_SSH }, { "SFTP", TV_PROTO_SSH }, { "SCP", TV_PROTO_SSH }, { "Shell", TV_PROTO_SSH } };
	*tag_len = 0;
	const char *c = line ? strstr(line, ": ") : NULL;
	if (!c || c - line < 1 || c - line > 20) return 0;
	for (unsigned i = 0; i < sizeof(tags) / sizeof(tags[0]); i++)
		if ((int)strlen(tags[i].tag) == c - line && !strncmp(line, tags[i].tag, (size_t)(c - line))) { *tag_len = (int)(c - line) + 2; return tags[i].proto; }
	return 0;
}

int tv_client_byte(int proto, int num)
{
	if (proto < 1 || proto > 3 || num < 1 || num > 4) return TV_CL_NONE;
	return 0x10 + (proto - 1) * 4 + (num - 1);
}

int tv_client_decode(int byte, int *proto, int *num)
{
	if (byte < 0x10 || byte >= 0x10 + 12) return 0;
	*proto = (byte - 0x10) / 4 + 1; *num = (byte - 0x10) % 4 + 1;
	return 1;
}

int tv_page_key(int page, int key)
{
	if (page == TV_PAGE_MAIN && key == TV_KEY_X) return TV_PAGE_STATUS;
	if (page == TV_PAGE_STATUS && key == TV_KEY_X) return TV_PAGE_LOG;
	if (page == TV_PAGE_STATUS && key == TV_KEY_B) return TV_PAGE_MAIN;
	if (page == TV_PAGE_LOG && key == TV_KEY_B) return TV_PAGE_STATUS;
	return page;
}

int tv_free_refresh_due(int busy, int have, int dirty, unsigned now_ms, unsigned last_ms, unsigned period_ms)
{
	if (busy) return 0;
	if (!have || dirty) return 1;
	return (int)(now_ms - last_ms) >= (int)period_ms;                  /* wrap safe */
}

int tv_clear_key(int page, int key) { return page == TV_PAGE_STATUS && key == TV_KEY_Z; }

int tv_update_key(int *ask, int *hidden, int offer, int where, int key)
{
	if (!offer) { *ask = 0; return TV_UPD_PASS; }
	if (where == TV_UPD_MAIN) {
		*ask = 0;
		if (key == TV_KEY_B && !*hidden) { *hidden = 1; return TV_UPD_CONSUMED; }
		return TV_UPD_PASS;
	}
	if (where == TV_UPD_ROW) {
		if (key == TV_KEY_A) {
			if (!*ask) { *ask = 1; return TV_UPD_CONSUMED; }
			*ask = 0; return TV_UPD_INSTALL;
		}
		if (key == TV_KEY_B && *ask) { *ask = 0; return TV_UPD_CONSUMED; }
		*ask = 0;                                   /* any other key cancels the ask and does its own job */
		return TV_UPD_PASS;
	}
	*ask = 0;
	return TV_UPD_PASS;
}

int tv_blink_phase(unsigned now) { return (int)((now / 500) & 1); }

int tv_redraw_due(int dirty, unsigned now, int *last_phase)
{
	int ph = tv_blink_phase(now);
	if (!dirty && ph == *last_phase) return 0;
	*last_phase = ph;
	return 1;
}

int tv_screen_kind(int menu_open, int leave_open, int cols, int rows)
{
	if (menu_open) return TV_SCR_MENU;
	if (leave_open && !(cols >= 64 && rows >= 24)) return TV_SCR_LEAVE_PAGE;
	return TV_SCR_PAGE;
}

int tv_status_visible(int page, int menu_open, int leave_open, int cols, int rows)
{
	return page == TV_PAGE_STATUS && tv_screen_kind(menu_open, leave_open, cols, rows) == TV_SCR_PAGE;
}

int tv_key_owner(int leave_open, int menu_open, int y_down)
{
	if (leave_open) return TV_OWN_LEAVE;
	if (menu_open || y_down) return TV_OWN_MENU;
	return TV_OWN_PAGE;
}

void tv_menu_offer_sync(int *pos, int *ask, int had, int has)
{
	had = had != 0; has = has != 0;
	if (had == has) return;
	*ask = 0;
	*pos += has - had;
	if (*pos < 0) *pos = 0;                                  /* the cursor was on the Install row that went away: the first item */
}

int tv_netbios_on(int configured, int state) { return configured && state >= 0; }

int tv_menu_top(int sel_row, int top, int rows_shown, int total)
{
	int max = total > rows_shown ? total - rows_shown : 0;
	if (top > max) top = max;
	if (top < 0) top = 0;
	if (rows_shown > 0) {
		if (sel_row < top) top = sel_row;
		else if (sel_row > top + rows_shown - 1) top = sel_row - rows_shown + 1;
	}
	if (top > max) top = max;
	if (top < 0) top = 0;
	return top;
}

int tv_xfers_active(const unsigned *last, int n, unsigned now, unsigned window)
{
	int count = 0;
	for (int i = 0; i < n; i++)
		if (last[i] && (int)(now - last[i]) < (int)window) count++;          /* a stamp a little ahead of now (another thread) counts as just now */
	return count;
}

tv_leave_state tv_leave_step(int held_ms, int xfers, int saves)
{
	if (xfers < 0) xfers = 0;
	if (saves < 0) saves = 0;
	if (xfers == 0 && saves == 0) return TV_LEAVE_NOW;
	if (held_ms <= 0) return TV_LEAVE_ASK;
	if (held_ms >= TV_LEAVE_HOLD_MS) return TV_LEAVE_GO;
	return TV_LEAVE_HOLD;
}

int tv_leave_key(tv_leave_ctx *c, int start_down, int back_down, int start_held, unsigned now, int xf, int sv)
{
	if (!c->open) {
		if (!start_down) return TV_LK_NONE;
		if (tv_leave_step(0, xf, sv) == TV_LEAVE_NOW) return TV_LK_EXIT;
		*c = (tv_leave_ctx){ .open = 1 };
		return TV_LK_REDRAW;
	}
	if (back_down) { *c = (tv_leave_ctx){0}; return TV_LK_REDRAW; }
	if (!xf && !sv) { *c = (tv_leave_ctx){0}; return TV_LK_EXIT; }
	if (!start_held) {
		c->armed = 1;
		if (c->since) { c->since = 0; return TV_LK_REDRAW; }
	} else if (c->armed) {
		if (!c->since) c->since = now ? now : 1;
		if (now - c->since >= TV_LEAVE_HOLD_MS) { *c = (tv_leave_ctx){0}; return TV_LK_EXIT_FORCE; }
	}
	return TV_LK_NONE;
}

int tv_leave_secs(int held_ms)
{
	if (held_ms <= 0) return TV_LEAVE_HOLD_MS / 1000;
	if (held_ms >= TV_LEAVE_HOLD_MS) return 1;
	int s = (TV_LEAVE_HOLD_MS - held_ms + 999) / 1000;
	return s < 1 ? 1 : s;
}

int tv_leave_cells(int held_ms, int width)
{
	if (held_ms <= 0 || width <= 0) return 0;
	long long c = (long long)width * held_ms / TV_LEAVE_HOLD_MS;
	return c > width ? width : (int)c;
}

static void count_text(char *out, size_t n, int count, const char *one, const char *many)
{
	if (count > 99) snprintf(out, n, "99+ %s", many);
	else snprintf(out, n, "%d %s", count, count == 1 ? one : many);
}

void tv_leave_counts(char *out, int n, int xfers, int saves, int with_running)
{
	char a[32] = "", b[32] = "";
	if (xfers < 0) xfers = 0;
	if (saves < 0) saves = 0;
	if (xfers) count_text(a, sizeof(a), xfers, "transfer", "transfers");
	if (saves) count_text(b, sizeof(b), saves, "save write", "save writes");
	snprintf(out, (size_t)n, "%s%s%s%s", a, xfers && saves ? ", " : "", b, (xfers || saves) && with_running ? " running" : "");
}

void tv_busy_text(char *out, int n, int xfers, int saves)
{
	char a[32] = "", b[32] = "";
	if (xfers < 0) xfers = 0;
	if (saves < 0) saves = 0;
	if (!xfers && !saves) { if (n > 0) out[0] = 0; return; }
	if (xfers) count_text(a, sizeof(a), xfers, "transfer", "transfers");
	if (saves) count_text(b, sizeof(b), saves, "save write", "save writes");
	int single = (xfers ? 1 : 0) + (saves ? 1 : 0) == 1;
	int count = xfers ? xfers : saves;
	snprintf(out, (size_t)n, "%s%s%s%s", a, xfers && saves ? " and " : "", b, single && count == 1 ? " is running" : " are running");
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

/* ---------- row building ---------- */

#define MAXCOLS 90

static int vis_len(const char *s)
{
	int n = 0;
	for (; *s; s++) {
		if (*s == 0x1b) {
			while (s[1] && !((s[1] >= 'A' && s[1] <= 'Z') || (s[1] >= 'a' && s[1] <= 'z'))) s++;
			if (s[1]) s++;
			continue;
		}
		n++;
	}
	return n;
}

/* stores one row, cut at w visible characters; nothing once rows rows exist */
static void put_raw(tv_screen *o, int rows, int w, const char *text)
{
	if (o->n >= rows || o->n >= TV_MAX_ROWS) return;
	char *row = o->row[o->n++];
	int seen = 0;
	size_t k = 0;
	for (const char *p = text; *p && k < TV_ROW_BYTES - 1; p++) {
		if (*p == 0x1b) {
			size_t start = k;
			row[k++] = *p;
			while (p[1] && k < TV_ROW_BYTES - 1 && !((p[1] >= 'A' && p[1] <= 'Z') || (p[1] >= 'a' && p[1] <= 'z'))) row[k++] = *++p;
			if (p[1] && k < TV_ROW_BYTES - 1) row[k++] = *++p;
			else { k = start; break; }
			continue;
		}
		if (seen >= w) break;
		row[k++] = *p;
		seen++;
	}
	row[k] = 0;
}

static void add(char *buf, size_t size, const char *s)
{
	size_t l = strlen(buf);
	if (l < size - 1) snprintf(buf + l, size - l, "%s", s);
}

static void addf(char *buf, size_t size, const char *fmt, ...)
{
	char t[TEXT_BYTES];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(t, sizeof(t), fmt, ap);
	va_end(ap);
	add(buf, size, t);
}

/* spaces up to exactly w visible characters (a bar is exactly w wide) */
static void pad_to(char *buf, size_t size, int w)
{
	int v = vis_len(buf);
	size_t l = strlen(buf);
	while (v < w && l < size - 1) { buf[l++] = ' '; v++; }
	buf[l] = 0;
}

/* A sink hands rows of a scrolling page out: rows `skip` .. `skip + limit - 1` of the page body are stored, the others only counted. */
typedef struct { tv_screen *o; int rows, w, skip, limit, idx; } sink;

static void sput(sink *s, const char *text)
{
	if (s->idx >= s->skip && s->idx < s->skip + s->limit) put_raw(s->o, s->rows, s->w, text);
	s->idx++;
}

static void sputf(sink *s, const char *fmt, ...)
{
	char t[TEXT_BYTES];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(t, sizeof(t), fmt, ap);
	va_end(ap);
	sput(s, t);
}

static int is_alnum(int c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

/* rule L / rule W: the pieces of t (leading and trailing spaces trimmed); the first piece has room w1, the others w2 */
static int wrap_text(const char *t, int len, int w1, int w2, int *off, int *ln, int max)
{
	int n = 0, w = w1 < 1 ? 1 : w1, s = 0, e = len;
	if (w2 < 1) w2 = 1;
	while (s < e && t[s] == ' ') s++;
	while (e > s && t[e - 1] == ' ') e--;
	while (e - s > w && n < max - 1) {
		int cut = -1;
		if (t[s + w] == ' ') cut = w;
		else {
			for (int i = w - 1; i >= 1; i--) if (!is_alnum((unsigned char)t[s + i])) { cut = i + 1; break; }
			if (cut < 0) cut = w;
		}
		int pe = s + cut;
		while (pe > s && t[pe - 1] == ' ') pe--;
		off[n] = s; ln[n] = pe - s; n++;
		s += cut;
		while (s < e && t[s] == ' ') s++;
		w = w2;
	}
	off[n] = s; ln[n] = e - s; n++;
	return n;
}

/* rows of a label and a wrapped text (rule W, indent = the label width); returns the rows made */
static void wrapped(sink *s, const char *label, int indent, const char *colour, const char *text, int maxrows)
{
	int off[16], ln[16], n = wrap_text(text, (int)strlen(text), s->w - indent, s->w - indent, off, ln, 16);
	if (n > maxrows) n = maxrows;
	for (int i = 0; i < n; i++) {
		char t[TEXT_BYTES], piece[TEXT_BYTES];
		snprintf(piece, sizeof(piece), "%.*s", ln[i], text + off[i]);
		if (i == 0) snprintf(t, sizeof(t), "%s%s%s%s", C_DIM, label, colour, piece);
		else snprintf(t, sizeof(t), "%*s%s%s", indent, "", colour, piece);
		sput(s, t);
	}
}

static void status_value(sink *s, const char *label, const char *value)
{
	int room = s->w - LABEL_WS;
	if (room <= 0) { sput(s, label); return; }
	while (*value) {
		int len = (int)strlen(value);
		if (len > room) len = room;
		sputf(s, "%s" C_VALUE "%.*s", label, len, value);
		value += len;
		label = "         ";
	}
}

/* ---------- the top bar ---------- */

void tv_title_row(char *out, size_t n, const tv_state *st, int w)
{
	char up[16], dn[16], left[64], right[64];
	int spaced = w >= 64;
	tv_fmt_rate(up, st->up_rate, spaced);
	tv_fmt_rate(dn, st->down_rate, spaced);
	/* two fixed width fields: the arrows and the units never move, the number is right aligned inside its field (8 characters "888 kbps" at 64 columns, 7 characters "888kbps" in the tight modes) */
	int fw = spaced ? 8 : 7;
	snprintf(right, sizeof(right), TV_UP "%s%*s " TV_DOWN "%s%*s", spaced ? " " : "", fw, up, spaced ? " " : "", fw, dn);
	snprintf(left, sizeof(left), "gcremote v%s%s", st->version ? st->version : "", st->build_mark ? st->build_mark : "");
	if ((int)strlen(left) + 1 + (int)strlen(right) > w) snprintf(left, sizeof(left), "gcremote");
	int lr = (int)strlen(left), rr = (int)strlen(right);
	if (lr + 1 + rr > w) { snprintf(out, n, C_TITLE "%s", left); }
	else snprintf(out, n, C_TITLE "%s%*s%s", left, w - lr - rr, "", right);
	pad_to(out, n, w);
}

/* Keep the button hints together at the right edge and the scroll range at the left. */
static void legend_bar(char *out, size_t n, int w, const char *const *items, int count, const char *name, const char *position)
{
	const char *range = position ? position : "";
	char left[64];
	if (w >= 64 && name) snprintf(left, sizeof(left), "%s%s%s", name, *range ? "  " : "", range);
	else snprintf(left, sizeof(left), "%s", range);
	int length = (int)strlen(left), room = w - length - !!length, used = 0;
	for (int i = 0; i < count; i++) used += vis_len(items[i]);
	int gap = used + 2 * (count - 1) <= room ? 2 : 1;
	while (count > 1 && used + gap * (count - 1) > room) { used -= vis_len(*items++); count--; }
	int pad = w - length - used - gap * (count - 1);
	snprintf(out, n, C_KEY "%s%*s", left, pad > 0 ? pad : !!length, "");
	for (int i = 0; i < count; i++) addf(out, n, "%*s%s", i ? gap : 0, "", items[i]);
	pad_to(out, n, w);
}

static void top_bar(tv_screen *o, int rows, int w, const tv_state *st, const char *const *items, int count, const char *name, const char *position)
{
	char t[TEXT_BYTES];
	tv_title_row(t, sizeof(t), st, w);
	put_raw(o, rows, w, t);
	legend_bar(t, sizeof(t), w, items, count, name, position);
	put_raw(o, rows, w, t);
}

/* ---------- log entries (rule L) ---------- */

typedef struct { int level, proto, num; char text[TEXT_BYTES]; int np, off[128], ln[128]; } ent;

static void ent_load(ent *e, const char *p, int len, int w, int show_stamp)
{
	e->level = TV_LV_INFO; e->proto = 0; e->num = 0;
	int cl = TV_CL_NONE;
	const char *stamp = NULL;
	if (len >= 2 && (unsigned char)p[0] >= 1 && (unsigned char)p[0] <= 3 && ((unsigned char)p[1] == TV_CL_NONE || ((unsigned char)p[1] >= 0x10 && (unsigned char)p[1] < 0x1c))) {
		e->level = (unsigned char)p[0]; cl = (unsigned char)p[1];
		p += 2; len -= 2;
		if (len > LOG_STAMP_LEN && *p == TV_LOG_STAMP) {
			if (show_stamp) stamp = p + 1;
			p += 1 + LOG_STAMP_LEN; len -= 1 + LOG_STAMP_LEN;
		}
	}
	int cap = (int)sizeof(e->text) - 1 - (stamp ? LOG_STAMP_LEN : 0);
	if (len > cap) len = cap;
	for (int i = 0; i < len; i++) {
		unsigned char c = (unsigned char)p[i];
		e->text[i] = c == '\t' ? ' ' : (c < 0x20 || c == 0x7f) ? '?' : (char)c;
	}
	e->text[len] = 0;
	int off = 0;
	if (tv_client_decode(cl, &e->proto, &e->num) && e->level == TV_LV_INFO) {
		int tag;
		if (tv_service(e->text, &tag)) off = tag;
	} else if (e->level == TV_LV_INFO) e->proto = 0;
	if (e->level != TV_LV_INFO) e->proto = 0;                     /* a warning or error has no square (the > replaces it) */
	if (stamp) {
		memmove(e->text + LOG_STAMP_LEN, e->text + off, len - off + 1);
		memcpy(e->text, stamp, LOG_STAMP_LEN);
		len += LOG_STAMP_LEN - off;
		off = 0;
	}
	int a = w - 3;
	e->np = wrap_text(e->text + off, len - off, a, a, e->off, e->ln, 128);
	for (int i = 0; i < e->np; i++) e->off[i] += off;
}

static void ent_row(const ent *e, int k, char *out, size_t n)
{
	char piece[TEXT_BYTES];
	snprintf(piece, sizeof(piece), "%.*s", e->ln[k], e->text + e->off[k]);
	if (e->level == TV_LV_WARN || e->level == TV_LV_ERR) {
		const char *band = e->level == TV_LV_ERR ? C_ERRBAR : C_WARNBAR;
		if (k == 0) snprintf(out, n, " %s>%s %s" C_RESET, e->level == TV_LV_ERR ? C_MARK_ERR : C_MARK_WARN, band, piece);
		else snprintf(out, n, "  %s %s" C_RESET, band, piece);
	} else if (k == 0 && e->proto) {
		const char *sq = e->proto == TV_PROTO_SMB ? C_SQ_SMB : e->proto == TV_PROTO_FTP ? C_SQ_FTP : C_SQ_SSH;
		snprintf(out, n, " %s%d" C_RESET " " C_VALUE "%s", sq, e->num, piece);
	} else if (k == 0) snprintf(out, n, " " C_DIM ">" C_VALUE " %s", piece);
	else snprintf(out, n, "   " C_VALUE "%s", piece);
}

/* the text without its trailing newlines, and the number of entries in it */
static int log_len(const char *log) { int l = log ? (int)strlen(log) : 0; while (l && log[l - 1] == '\n') l--; return l; }
static int log_entries(const char *log, int len)
{
	if (!len) return 0;
	int n = 1;
	for (int i = 0; i < len; i++) if (log[i] == '\n') n++;
	return n;
}

/* the start of the entry that ends at `end` (exclusive); the entry before it ends one byte earlier than that start */
static int entry_start(const char *log, int end)
{
	int s = end;
	while (s > 0 && log[s - 1] != '\n') s--;
	return s;
}

/* where the entries end when `back` newest entries are left out */
static int end_for_back(const char *log, int len, int back)
{
	int end = len;
	for (int i = 0; i < back && end > 0; i++) {
		int s = entry_start(log, end);
		end = s > 0 ? s - 1 : 0;
	}
	return end;
}

/* stores up to `area` rows: the newest entries that end at `end`, the oldest of them possibly cut to its last rows; *shown = entries with a row on screen */
static void emit_log(tv_screen *o, int rows, int w, const char *log, int end, int area, int show_stamp, int *shown)
{
	static const int MAXE = 64;
	int st[64], en[64], ne = 0, sum = 0, e_end = end;
	ent e;
	*shown = 0;
	if (area <= 0 || end <= 0) return;
	while (e_end > 0 && sum < area && ne < MAXE) {
		int s = entry_start(log, e_end);
		ent_load(&e, log + s, e_end - s, w, show_stamp);
		st[ne] = s; en[ne] = e_end; ne++;
		sum += e.np;
		e_end = s > 0 ? s - 1 : 0;
	}
	int skip = sum > area ? sum - area : 0;
	*shown = ne;
	for (int i = ne - 1; i >= 0; i--) {
		ent_load(&e, log + st[i], en[i] - st[i], w, show_stamp);
		for (int k = skip; k < e.np; k++) {
			char t[TEXT_BYTES];
			ent_row(&e, k, t, sizeof(t));
			put_raw(o, rows, w, t);
		}
		skip = 0;
	}
}

/* ---------- the main page ---------- */

#define LOGS_ROWS 64

static const char *folder_color(const tv_folder *f, int blink)
{
	if (f->state == TV_DEV_READING) return blink ? C_GOOD : C_DIM;
	if (f->busy || f->unformatted || f->state == TV_DEV_WARN) return C_WARN;
	return f->state == TV_DEV_DIM ? C_DIM : C_GOOD;
}

/* the gap between the items of a line (Devices names, Clients squares, key line items): two spaces from 64 columns, one in the tight 32 / 36 column modes */
static int gap(int w) { return w >= 64 ? 2 : 1; }
#define SEP(w) ((w) >= 64 ? "  " : " ")

/* the Devices block: names greedy on rows of w - 8 characters, at most maxrows rows, the last ending in "+N more" when names are left */
static int devices_block(const tv_state *st, int w, int maxrows, char out[][TV_ROW_BYTES], int cap)
{
	int nf = st->nfolders > TV_MAX_FOLDERS ? TV_MAX_FOLDERS : st->nfolders, avail = w - LABEL_W, sep = gap(w);
	int n = nf;
	if (maxrows > cap) maxrows = cap;
	if (n == 0) { snprintf(out[0], TV_ROW_BYTES, C_DIM "Devices"); return 1; }
	int rowstart[TV_MAX_FOLDERS] = { 0 }, nr = 1, used = 0, i;
	int len[TV_MAX_FOLDERS];
	for (i = 0; i < n; i++) {
		const tv_folder *f = &st->folders[i];
		len[i] = (int)strlen(f->name) + !!f->start;
	}
	for (i = 0; i < n; i++) {
		int after = used + (used ? sep : 0) + len[i];
		if (used && after > avail) {
			if (nr == maxrows) break;
			rowstart[nr++] = i; used = 0; after = len[i];
		}
		used = after;
	}
	int left = n - i;                                            /* names that did not fit */
	if (left > 0) {                                              /* take names back until "+N more" fits on the last row */
		for (;;) {
			char more[24];
			snprintf(more, sizeof(more), "+%d more", left);
			int u = 0;
			for (int k = rowstart[nr - 1]; k < i; k++) u += (u ? sep : 0) + len[k];
			if (u == 0 || u + (u ? sep : 0) + (int)strlen(more) <= avail || i <= rowstart[nr - 1]) break;
			i--; left++;
		}
	}
	for (int r = 0; r < nr; r++) {
		int from = rowstart[r], to = r + 1 < nr ? rowstart[r + 1] : i;
		char t[TEXT_BYTES];
		snprintf(t, sizeof(t), "%s", r == 0 ? C_DIM "Devices " : "        ");
		for (int k = from; k < to; k++) {
			const tv_folder *f = &st->folders[k];
			addf(t, sizeof(t), "%s%s%s%s", k > from ? SEP(w) : "", folder_color(f, st->blink), f->name, f->start ? C_VALUE "*" : "");
		}
		if (r == nr - 1 && left > 0) addf(t, sizeof(t), "%s" C_DIM "+%d more", to > from ? SEP(w) : "", left);
		snprintf(out[r], TV_ROW_BYTES, "%s", t);
	}
	return nr;
}

static int clients_block(const tv_state *st, int w, char *out, size_t n)
{
	int on_ssh = st->ssh && st->ssh_state >= 0, on_smb = st->smb, on_ftp = st->ftp, any = 0;
	if (!st->net_ready) return 0;
	snprintf(out, n, C_DIM "Clients ");
	if (on_ssh) { addf(out, n, C_SQ_SSH "%d/%d" C_SSH " SSH", st->ssh_n, st->ssh_max); any++; }
	if (on_smb) { addf(out, n, "%s" C_SQ_SMB "%d/%d" C_SMB " SMB", any ? (w >= 64 ? C_RESET "  " : C_RESET " ") : "", st->smb_n, st->smb_max); any++; }
	if (on_ftp) { addf(out, n, "%s" C_SQ_FTP "%d/%d" C_FTP " FTP", any ? (w >= 64 ? C_RESET "  " : C_RESET " ") : "", st->ftp_n, st->ftp_max); any++; }
	return any;
}

static void key_line(const tv_state *st, int w, char *out, size_t n)
{
	const char *frame = "";
	if (st->blink && st->err_new) frame = C_FRAME_ERR;
	else if (st->blink && st->warn_new) frame = C_FRAME_WARN;
	char status[64];
	snprintf(status, sizeof(status), "%sX:status" C_KEY, frame);
	const char *items[] = { status, "Y:setup", "START:exit" };
	legend_bar(out, n, w, items, 3, "Home", NULL);
}

static void notice_row(const tv_state *st, int w, char *out, size_t n)
{
	char text[96];
	snprintf(text, sizeof(text), "Update %s available", st->update_tag);
	if ((int)strlen(text) > w) snprintf(text, sizeof(text), "Update %s avail", st->update_tag);
	snprintf(out, n, C_NOTICE "%s", text);
	pad_to(out, n, w);
}

/* a label and a value; a value too long for the row continues on the next rows, under the value, broken after
 * the last \ / or @ that fits (else a dot, else anywhere) so an address stays readable */
static void label_rows(char out[][TV_ROW_BYTES], int *n, int cap, int w, const char *label, const char *value)
{
	int avail = w - LABEL_W, len = (int)strlen(value), at = 0;
	if (avail < 10) {                                  /* no room to break up an address: the value alone */
		if (*n < cap) snprintf(out[(*n)++], TV_ROW_BYTES, C_VALUE "%s", value);
		return;
	}
	while (*n < cap) {
		int take = len - at;
		if (take > avail) {
			int major = 0, minor = 0;
			for (int i = 0; i < avail; i++) {
				char c = value[at + i];
				if (c == '\\' || c == '/' || c == '@') major = i + 1;
				else if (c == '.') minor = i + 1;
			}
			take = major ? major : minor ? minor : avail;
		}
		snprintf(out[(*n)++], TV_ROW_BYTES, "%s" C_VALUE "%.*s", at ? "        " : label, take, value + at);
		at += take;
		if (at >= len) break;
	}
}

/* the connect block: Host, SMB, FTP, SSH (or Address and the hint), or the network status. Returns the rows. */
static int net_block(const tv_state *st, int w, char out[][TV_ROW_BYTES], int cap)
{
	int n = 0;
	if (!st->net_ready) {
		const char *status = st->status ? st->status : "";
		int off[8], ln[8], np = wrap_text(status, (int)strlen(status), w - LABEL_W, w - LABEL_W, off, ln, 8);
		for (int i = 0; i < np && i < 2 && n < cap; i++)
			snprintf(out[n++], TV_ROW_BYTES, "%s%s%.*s", i == 0 ? C_DIM "Network " : "        ", C_WARN, ln[i], status + off[i]);
		return n;
	}
	const char *ip = st->ip ? st->ip : "", *host = st->host ? st->host : "";
	const char *mode = st->dhcp ? " (DHCP)" : " (static)";
	int hl = (int)strlen(host), show_mode = LABEL_W + hl + (int)strlen(mode) <= w;
	snprintf(out[n++], TV_ROW_BYTES, C_DIM "Host    " C_VALUE "%s%s%s", host, show_mode ? C_DIM : "", show_mode ? mode : "");
	char v[TV_ROW_BYTES];
	if (st->smb) {
		snprintf(v, sizeof(v), "\\\\%s\\gamecube", (st->dhcp && st->netbios) ? host : ip);
		label_rows(out, &n, cap, w, C_DIM "SMB     ", v);
	}
	if (st->ftp) { snprintf(v, sizeof(v), "ftp://%s", ip); label_rows(out, &n, cap, w, C_DIM "FTP     ", v); }
	if (st->ssh && st->ssh_state >= 0) { snprintf(v, sizeof(v), "gamecube@%s", ip); label_rows(out, &n, cap, w, C_DIM "SSH     ", v); }
	if (!st->smb && !st->ftp && !st->ssh) {
		label_rows(out, &n, cap, w, C_DIM "Address ", ip);
		if (n < cap) snprintf(out[n++], TV_ROW_BYTES, C_WARN "All services off (Y:setup)");
	}
	return n;
}

static void main_page(const tv_state *st, tv_screen *o, int rows, int w)
{
	char net[10][TV_ROW_BYTES], dev[TV_MAX_FOLDERS][TV_ROW_BYTES], cl[TV_ROW_BYTES], t[TEXT_BYTES];
	int have_notice = st->update_tag && st->update_tag[0] && !st->update_hidden;
	int nn = net_block(st, w, net, 10);
	int nd = devices_block(st, w, TV_MAX_FOLDERS, dev, TV_MAX_FOLDERS);
	int have_cl = clients_block(st, w, cl, sizeof(cl)), host_row = st->net_ready;
	int left = rows - (3 + have_notice + nn + nd);
	if (left <= LOG_MIN) have_cl = 0;
	if (left < LOG_MIN && host_row && nn > 0) { memmove(net[0], net[1], (size_t)(--nn) * TV_ROW_BYTES); left++; }
	if (left < 1) nd = devices_block(st, w, rows - 4 - have_notice - nn > 0 ? rows - 4 - have_notice - nn : 1, dev, TV_MAX_FOLDERS);
	key_line(st, w, t, sizeof(t));
	char tt[TEXT_BYTES];
	tv_title_row(tt, sizeof(tt), st, w);
	put_raw(o, rows, w, tt);
	put_raw(o, rows, w, t);
	if (have_notice) { notice_row(st, w, t, sizeof(t)); put_raw(o, rows, w, t); }
	for (int i = 0; i < nn; i++) put_raw(o, rows, w, net[i]);
	for (int i = 0; i < nd; i++) put_raw(o, rows, w, dev[i]);
	if (have_cl) put_raw(o, rows, w, cl);
	snprintf(t, sizeof(t), C_KEY "Activity");
	pad_to(t, sizeof(t), w);
	put_raw(o, rows, w, t);
	int area = rows - o->n;
	if (area < 0) area = 0;
	int len = log_len(st->log), shown;
	o->log_rows = area; o->back = 0;
	emit_log(o, rows, w, st->log ? st->log : "", len, area, 0, &shown);
}

/* ---------- the log page (5.5) ---------- */

/* stores a row at a fixed place (the rows below it are made first) */
static void put_at(tv_screen *o, int rows, int w, int idx, const char *text)
{
	int n = o->n;
	o->n = idx;
	put_raw(o, rows, w, text);
	o->n = n;
}

static void log_page(const tv_state *st, tv_screen *o, int rows, int w)
{
	const char *log = st->log ? st->log : "";
	int len = log_len(log), total = log_entries(log, len), area = rows - 2;
	if (area < 0) area = 0;
	/* how many entries from the oldest fit the page: the most that can be scrolled back is the rest */
	int k = 0, sum = 0;
	for (int p = 0; p < len;) {
		int e = p;
		while (e < len && log[e] != '\n') e++;
		ent x;
		ent_load(&x, log + p, e - p, w, 1);
		if (sum + x.np > area) break;
		sum += x.np; k++;
		p = e + 1;
	}
	int maxback = total - k;
	if (maxback > total - 1) maxback = total - 1;
	if (maxback < 0) maxback = 0;
	int back = st->back < 0 ? 0 : st->back > maxback ? maxback : st->back;
	int end = end_for_back(log, len, back), b = total - back, shown = 0;
	o->n = 2;                                               /* the two top bar rows are stored after the log rows are known */
	emit_log(o, rows, w, log, end, area, 1, &shown);
	int a = b - shown + 1;
	if (a < 1) a = 1;
	char position[32] = "", t[TEXT_BYTES];
	const char *items[] = { "B: back" };
	if (total && (a > 1 || b < total)) snprintf(position, sizeof(position), "%d-%d/%d", a, b, total);
	tv_title_row(t, sizeof(t), st, w);
	put_at(o, rows, w, 0, t);
	legend_bar(t, sizeof(t), w, items, 1, "Log", position);
	put_at(o, rows, w, 1, t);
	if (!total && area) put_raw(o, rows, w, C_DIM "No log entries");
	o->log_rows = area; o->back = back;
}

/* ---------- the status page (5.7) ---------- */

static void count_part(char *out, size_t n, unsigned c, const char *one, const char *many)
{
	if (c > 9999) snprintf(out, n, "9999+ %s", many);
	else snprintf(out, n, "%u %s", c, c == 1 ? one : many);
}


typedef struct { char text[64]; int len; } svc_item;

static void svc_add(svc_item *it, int *n, const char *colour, const char *fmt, ...)
{
	va_list ap;
	char plain[48];
	va_start(ap, fmt);
	vsnprintf(plain, sizeof(plain), fmt, ap);
	va_end(ap);
	svc_item *x = &it[(*n)++];
	snprintf(x->text, sizeof(x->text), "%s%s", colour, plain);
	x->len = (int)strlen(plain);
}

static void status_body(const tv_state *st, sink *s)
{
	int w = s->w;
	char t[TEXT_BYTES], a[48], b[48];
	/* attention: Problems, Saves, Update */
	{
		unsigned e = st->err_count, wn = st->warn_count;
		count_part(a, sizeof(a), e, "error", "errors");
		count_part(b, sizeof(b), wn, "warning", "warnings");
		snprintf(t, sizeof(t), C_DIM "Problems %s%s" C_VALUE ", %s%s", e ? C_ERRBAR : C_VALUE, a, wn ? C_WARN : C_VALUE, b);
		if (LABEL_WS + (int)strlen(a) + 2 + (int)strlen(b) + 12 <= w) addf(t, sizeof(t), C_VALUE " since start");
		sput(s, t);
		/* the last error and the last warning: what happened and when (uptime), two rows each, reserved (blank rows without one); Z clears them */
		for (int kind = 0; kind < 2; kind++) {
			const char *label = kind ? C_DIM "Warning  " : C_DIM "Error    ", *text = kind ? st->last_warn : st->last_err, *col = kind ? C_WARN : C_MARK_ERR;
			unsigned secs = kind ? st->last_warn_s : st->last_err_s;
			if (!text || !text[0]) { sputf(s, "%s" C_DIM "none", label); continue; }
			char stamp[24];
			tv_fmt_uptime(stamp, secs);
			int off[8], ln[8], first = w - LABEL_WS - (int)strlen(stamp) - 1, np = wrap_text(text, (int)strlen(text), first > 1 ? first : 1, w - LABEL_WS, off, ln, 8);
			sputf(s, "%s" C_DIM "%s %s%.*s", label, stamp, col, ln[0], text + off[0]);
			if (np > 1) { int l2 = ln[1]; if (np > 2 && l2 > w - LABEL_WS - 3) l2 = w - LABEL_WS - 3; sputf(s, "         %s%.*s%s", col, l2 > 0 ? l2 : 0, text + off[1], np > 2 ? "..." : ""); }
		}
		/* one row, always: the unfinished save is cut to the row (nothing moves when it comes or goes, item 10) */
		if (st->save_note && st->save_note[0]) sputf(s, C_DIM "Saves    " C_WARN "unfinished: %.*s", w - LABEL_WS - 12 > 0 ? w - LABEL_WS - 12 : 0, st->save_note);
		else if (st->saves_writing > 0) sputf(s, C_DIM "Saves    " C_WARN "writing now");
		else sputf(s, C_DIM "Saves    " C_VALUE "none pending");
	}
	/* devices */
	{
		int nf = st->nfolders > TV_MAX_FOLDERS ? TV_MAX_FOLDERS : st->nfolders;
		const char *check = st->disc_check == TV_DISC_QUEUED ? "Disc check queued" :
		                    st->disc_check == TV_DISC_CHECKING ? "Checking disc" : "";
		int gap = w - 7 - (int)strlen(check);
		if (*check && gap > 0) sputf(s, C_LABEL "Devices%*s" C_VALUE "%s", gap, "", check);
		else sput(s, C_LABEL "Devices");
		for (int i = 0; i < nf; i++) {
			const tv_folder *f = &st->folders[i];
			char name[64], size[24], total[24];
			snprintf(name, sizeof(name), "   %s%s%s", folder_color(f, st->blink), f->name, f->start ? C_VALUE "*" : "");
			int pad = 15 - vis_len(name), bar = w >= 64 ? 8 : 6;
			if (f->rom_total) {
				unsigned percent = f->rom_read >= f->rom_total ? 100 : (unsigned)((100ULL * f->rom_read) / f->rom_total);
				sputf(s, "%s%*s" C_VALUE "Reading ROM %u%%", name, pad, "", percent);
				continue;
			}
			if (f->note && f->note[0]) { sputf(s, "%s%*s" C_VALUE "%s", name, pad, "", f->note); continue; }
			if (f->unformatted) {
				char what[32];
				if (f->fs && f->fs[0]) snprintf(what, sizeof(what), "%s unsupported", f->fs);
				else snprintf(what, sizeof(what), "%s", f->fs ? "not formatted" : w >= 64 ? "unsupported format" : "unsupported");
				sputf(s, "%s%*s" C_WARN "%s", name, pad, "", what);
				continue;
			}
			if (f->state != TV_DEV_READY) { sput(s, name); continue; }
			long long bytes = f->blocks > 0 ? (long long)f->blocks * 8192 : f->total_bytes;
			if (f->blocks > 0) snprintf(total, sizeof(total), "%d blocks", f->blocks);
			else tv_fmt_size(total, bytes);
			if (f->free_bytes < 0) { sputf(s, "%s%*s" C_VALUE "%s", name, pad, "", total); continue; }
			char longer[56], shorter[32];                  /* "1.8 GB of 1.8 GB free", "9 of 59 blocks free"; "1.8 GB free" when it does not fit */
			if (f->blocks > 0) {
				snprintf(longer, sizeof(longer), "%lld of %d blocks free", f->free_bytes / 8192, f->blocks);
				snprintf(shorter, sizeof(shorter), "%lld block%s free", f->free_bytes / 8192, f->free_bytes / 8192 == 1 ? "" : "s");
			} else {
				tv_fmt_size(size, f->free_bytes);
				snprintf(shorter, sizeof(shorter), "%s free", size);
				if (bytes > 0) snprintf(longer, sizeof(longer), "%s of %s free", size, total);
				else snprintf(longer, sizeof(longer), "%s", shorter);
			}
			int used = bytes > f->free_bytes ? (int)(((bytes - f->free_bytes) * bar + bytes / 2) / bytes) : 0;
			if (bytes > 0) snprintf(t, sizeof(t), "%s%*s" C_GOOD "%.*s" C_DIM "%.*s" C_VALUE " ", name, pad, "", used, "########", bar - used, "........");
			else snprintf(t, sizeof(t), "%s%*s" C_VALUE, name, pad + bar + 1, "");
			int at = vis_len(t);
			const char *one = at + (int)strlen(longer) <= w ? longer : at + (int)strlen(shorter) <= w ? shorter : NULL;
			if (one) {
				addf(t, sizeof(t), "%s", one);
				sput(s, t);
			} else {
				sput(s, t);
				sputf(s, "%15s" C_VALUE "%s", "", 15 + (int)strlen(longer) <= w ? longer : shorter);
			}
		}
	}
	/* services */
	{
		svc_item it[5];
		int n = 0;
		{
			svc_item *x = it;
			int *c = &n;
			if (st->ftp) { if (st->net_ready) svc_add(x, c, C_FTP, "FTP on %d/%d", st->ftp_n, st->ftp_max); else svc_add(x, c, C_FTP, "FTP on"); }
			else svc_add(x, c, C_DIM, "FTP off");
			if (!st->ssh) svc_add(x, c, C_DIM, "SSH off");
			else if (st->ssh_state < 0) svc_add(x, c, C_WARN, "SSH failed");
			else if (st->net_ready) svc_add(x, c, C_SSH, "SSH on %d/%d", st->ssh_n, st->ssh_max);
			else svc_add(x, c, C_SSH, "SSH on");
			if (st->smb) { if (st->net_ready) svc_add(x, c, C_SMB, "SMB on %d/%d", st->smb_n, st->smb_max); else svc_add(x, c, C_SMB, "SMB on"); }
			else svc_add(x, c, C_DIM, "SMB off");
			svc_add(x, c, st->netbios ? C_VALUE : C_DIM, st->netbios ? "NetBIOS on" : "NetBIOS off");
		}
		int used = 0;
		char row[TEXT_BYTES];
		snprintf(row, sizeof(row), C_DIM "Services ");
		for (int i = 0; i < n; i++) {
			int after = used + (used ? 2 : 0) + it[i].len;
			if (used && after > w - LABEL_WS) { sput(s, row); snprintf(row, sizeof(row), C_DIM "         "); used = 0; after = it[i].len; }
			addf(row, sizeof(row), "%s%s", used ? C_DIM "  " : "", it[i].text);
			used = after;
		}
		sput(s, row);
		{
			const char *tag = st->update_latest && st->update_latest[0] ? st->update_latest : NULL;
			char u[96], tagbuf[48];
			if (!tag) { snprintf(tagbuf, sizeof(tagbuf), "v%s", st->version ? st->version : ""); tag = tagbuf; }
			if (st->update_tag && st->update_tag[0]) snprintf(u, sizeof(u), "%s available", st->update_tag);
			else if (st->update_mode == 0) snprintf(u, sizeof(u), "off");
			else if (st->update_check < 0) snprintf(u, sizeof(u), "check failed");
			else if (st->update_check == 2) snprintf(u, sizeof(u), "no release found");
			else if (st->update_check == 0) snprintf(u, sizeof(u), "not checked yet");
			else if (st->update_newer) snprintf(u, sizeof(u), "%s pending", tag);
			else snprintf(u, sizeof(u), "up to date");
			sputf(s, C_DIM "Update   " C_VALUE "%.*s", w - LABEL_WS > 0 ? w - LABEL_WS : 0, u);
		}
	}
	/* network */
	{
		if (!st->net_ready) wrapped(s, "Network  ", LABEL_WS, C_WARN, st->status ? st->status : "", 2);
		else {
			const char *mode = st->dhcp ? " (DHCP)" : " (static)", *ip = st->ip ? st->ip : "";
			sputf(s, C_DIM "Network  " C_VALUE "%s", st->net_adapter && st->net_adapter[0] ? st->net_adapter : "Network adapter");
			int show = LABEL_WS + (int)strlen(ip) + (int)strlen(mode) <= w;
			sputf(s, C_DIM "Address  " C_VALUE "%s%s%s", ip, show ? C_DIM : "", show ? mode : "");
			sputf(s, C_DIM "Gateway  " C_VALUE "%s", st->gateway && st->gateway[0] ? st->gateway : "unknown");
		}
	}
	/* about */
	{
		char up[24];
		tv_fmt_uptime(up, st->uptime_s);
		sputf(s, C_DIM "Version  " C_VALUE "v%s%s (%s)", st->version ? st->version : "", st->build_mark ? st->build_mark : "", st->git_hash ? st->git_hash : "");
		sputf(s, C_DIM "Uptime   " C_VALUE "%s", up);
		sputf(s, C_DIM "Storage  %s%s", st->data_path ? C_VALUE : C_WARN, st->data_path ? st->data_path : "none");
		if (st->ssh && st->ssh_state > 0 && st->ssh_key && st->ssh_key[0])
			status_value(s, C_DIM "SSH key  ", st->ssh_key);
		status_value(s, C_DIM "Started  ", st->launch_path && st->launch_path[0] ? st->launch_path : "unknown");
	}
}

static void status_page(const tv_state *st, tv_screen *o, int rows, int w)
{
	int A = rows - 2;
	if (A < 0) A = 0;
	sink s = { o, rows, w, 0, 0, 0 };
	status_body(st, &s);
	int T = s.idx, top = 0;
	if (T > A) { top = st->top < 0 ? 0 : st->top; if (top > T - A) top = T - A; }
	char position[32] = "";
	if (T > A) snprintf(position, sizeof(position), "%d-%d/%d", top + 1, top + A, T);
	const char *items[] = { "X:log", "Z:clear", "B:back" };
	top_bar(o, rows, w, st, items, 3, "Status", position);
	sink out = { o, rows, w, top, A, 0 };
	status_body(st, &out);
	o->status_rows = A; o->status_total = T;
}

/* ---------- the settings page (7.2) ---------- */

/* The settings page has fixed regions so nothing moves when a message or the update offer comes or goes (item 10): below the bar the message rows (blank when there is no message;
 * 1 row from 53 columns, 2 below: the longest message is 52 characters) and the Install row slot (blank when no update is offered); then the scrolling body, the items. */
static int settings_msg_rows(int w) { return w >= 53 ? 1 : 2; }
static int settings_help_rows(int w) { return w >= 64 ? 4 : w >= 32 ? 6 : 7; }

static void settings_body(const tv_state *st, sink *s)
{
	int w = s->w, sel = st->menu_sel, row = st->update_tag && st->update_tag[0] ? 1 : 0, wide = w >= 53;
	int n = st->menu_n > TV_MENU_MAX ? TV_MENU_MAX : st->menu_n;
	char t[TEXT_BYTES];
	for (int i = 0; i < n; i++, row++) {
		const tv_menu_item *m = &st->menu[i];
		const char *mark = sel == row ? C_TITLE ">" C_RESET : " ";
		const char *label = !wide && m->short_label ? m->short_label : m->label;
		char val[96];
		int label_width = wide ? 25 : 17;
		int room = w - 3 - label_width - (m->changed ? 2 : 0);
		if (m->text) {
			int i = 0;
			for (; i < room && i < (int)sizeof(val) - 1 && m->text[i]; i++)
				val[i] = (unsigned char)m->text[i] >= 32 && (unsigned char)m->text[i] < 127 ? m->text[i] : '?';
			val[i] = 0;
			if (i >= 3 && m->text[i]) memcpy(val + i - 3, "...", 3);
		} else snprintf(val, sizeof(val), "%s", m->on ? "On" : "Off");
		snprintf(t, sizeof(t), "%s " C_LABEL "%-*.*s %s%s%s", mark, label_width, label_width, label,
		         m->text ? C_VALUE : m->on ? C_GOOD : C_DIM, val, m->changed ? " " C_VALUE "*" : "");
		sput(s, t);
	}
	sputf(s, "%s " C_VALUE "%s", sel == row ? C_TITLE ">" C_RESET : " ", st->menu_restart ? "Save and restart" : "Save");       /* says what will happen with the changes made now */
}

static void settings_page(const tv_state *st, tv_screen *o, int rows, int w)
{
	int mr = settings_msg_rows(w), offer = st->update_tag && st->update_tag[0], fixed = mr + offer;
	int hr = settings_help_rows(w), foot = hr + 1;                  /* the help line of the highlighted row and the footer line sit at the bottom, fixed */
	int A = rows - 2 - fixed - foot;
	if (A < 0) A = 0;
	sink s = { o, rows, w, 0, 0, 0 };
	settings_body(st, &s);
	int T = s.idx, top = 0;
	if (T > A) { top = st->menu_top < 0 ? 0 : st->menu_top; if (top > T - A) top = T - A; }
	char position[32] = "", t[TEXT_BYTES];
	if (T > A) snprintf(position, sizeof(position), "%d-%d/%d", top + 1, top + A, T);
	const char *items[] = { "START:save", "B:back" };
	top_bar(o, rows, w, st, items, 2, "Setup", position);
	{                                                           /* the message rows: always there, blank without a message */
		int off[8], ln[8], n = 0;
		if (st->menu_msg && st->menu_msg[0]) n = wrap_text(st->menu_msg, (int)strlen(st->menu_msg), w - 1, w - 1, off, ln, 8);
		for (int i = 0; i < mr; i++) {
			if (i < n) { snprintf(t, sizeof(t), " " C_WARN "%.*s", ln[i], st->menu_msg + off[i]); put_raw(o, rows, w, t); }
			else put_raw(o, rows, w, "");
		}
	}
	if (offer) {
			const char *mark = st->menu_sel == 0 ? C_TITLE ">" C_RESET : " ";
			if (st->update_ask) snprintf(t, sizeof(t), "%s " C_NOTICE "A again to install, B cancels", mark);
			else snprintf(t, sizeof(t), "%s " C_VALUE "Install %s available", mark, st->update_tag);
			put_raw(o, rows, w, t);
	}
	sink out = { o, rows, w, top, A, 0 };
	settings_body(st, &out);
	o->menu_rows = A; o->menu_total = T;
	while (o->n < rows - foot && o->n < TV_MAX_ROWS) put_raw(o, rows, w, "");     /* the body may be shorter than its area: the bottom lines stay at the bottom */
	{
		const tv_menu_item *m = NULL;
		int n = st->menu_n > TV_MENU_MAX ? TV_MENU_MAX : st->menu_n, it = st->menu_sel - (offer ? 1 : 0);
		const char *key = "", *help = "", *label = "";
		if (offer && st->menu_sel == 0) { label = "Install"; key = "update"; help = "Install the newer release now."; }
		else if (it >= 0 && it < n) { m = &st->menu[it]; label = m->label; key = m->key ? m->key : ""; help = m->help ? m->help : ""; }
		else if (it == n) { label = "Save"; key = "Save"; help = st->menu_restart ? "Write config.ini and restart." : "Write config.ini."; }
		snprintf(t, sizeof(t), C_KEY " About %s", label);
		pad_to(t, sizeof(t), w);
		put_raw(o, rows, w, t);
		const char *desc[] = { help, m ? m->effects : NULL, m ? m->notice : NULL };
		for (int d = 0; d < 3 && o->n < rows - 1; d++) {
			if (!desc[d] || !desc[d][0]) continue;
			int off[8], ln[8], np = wrap_text(desc[d], (int)strlen(desc[d]), w - 1, w - 1, off, ln, 8);
			for (int i = 0; i < np && o->n < rows - 1; i++) {
				snprintf(t, sizeof(t), " %s%.*s", d == 2 ? C_WARN : C_VALUE, ln[i], desc[d] + off[i]);
				put_raw(o, rows, w, t);
			}
		}
		while (o->n < rows - 1) put_raw(o, rows, w, "");
		snprintf(t, sizeof(t), " " C_DIM "%s", key);
		put_raw(o, rows, w, t);
	}
	o->menu_sel0 = offer ? -1 : 0;                              /* the body row of the first row the cursor can stop on (-1: the Install row above the body) */
}

const char *tv_keyboard_row(int layout, int row)
{
	static const char *const keys[][4] = {
		{ "1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm- ." },
		{ "1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM_ ." },
		{ "!@#$%^&*()", "-_=+[]{}<>", "\\/|:,.?~`", "'\" " },
		{ "123", "456", "789", "0." },
	};
	return keys[layout][row];
}

static void keyboard_page(const tv_state *st, tv_screen *o, int rows, int w)
{
	const char *items[] = { "B:erase", "START:OK" };
	top_bar(o, rows, w, st, items, 2, "Keyboard", NULL);
	char row[TEXT_BYTES], view[128];
	const char *value = st->keyboard_text ? st->keyboard_text : "";
	int len = (int)strlen(value), width = w - 3, head = len > width ? len - width + 1 : 0;
	snprintf(row, sizeof(row), " " C_LABEL "%s", st->keyboard_title ? st->keyboard_title : "");
	put_raw(o, rows, w, row);
	int k = 0;
	if (head) view[k++] = '<';
	for (int i = head; i < len && k < (int)sizeof(view) - 2; i++) {
		unsigned char c = (unsigned char)value[i];
		view[k++] = st->keyboard_secret && !st->keyboard_show ? '*' : c < 32 || c > 126 ? '?' : (char)c;
	}
	view[k] = '\0';
	snprintf(row, sizeof(row), " " C_VALUE "%s_", view);
	put_raw(o, rows, w, row);
	for (int r = 0; r < 4; r++) {
		const char *keys = tv_keyboard_row(st->keyboard_layout, r);
		int cell = w >= 30 ? 3 : 2;
		row[0] = 0;
		for (int c = 0; keys[c]; c++) {
			int chosen = r == st->keyboard_row && c == st->keyboard_col;
			addf(row, sizeof(row), "%s%*s%c " C_RESET, chosen ? C_NOTICE : C_VALUE, cell - 2, "", keys[c] == ' ' ? '_' : keys[c]);
		}
		put_raw(o, rows, w, row);
	}
	put_raw(o, rows, w, C_DIM " Hold B:cancel");
	if (st->keyboard_layout != TV_KB_IP) put_raw(o, rows, w, C_DIM " X:shift/symbols  _:space");
	if (st->keyboard_secret) put_raw(o, rows, w, st->keyboard_show ? C_DIM " Y:hide password" : C_DIM " Y:show password");
	if (st->keyboard_msg) {
		snprintf(row, sizeof(row), " " C_WARN "%s", st->keyboard_msg);
		put_raw(o, rows, w, row);
	}
}

void tv_zone_step(tv_zone *z, int dir)
{
	switch (z->row) {
	case 0: z->automatic = !z->automatic; break;
	case 1: z->negative = !z->negative; break;
	case 2:
		z->hours += dir;
		if (z->hours < 0) z->hours = 0;
		if (z->hours > 14) z->hours = 14;
		if (z->hours == 14) z->minutes = 0;
		break;
	case 3:
		if (z->hours < 14) z->minutes = (z->minutes + 60 + dir * 15) % 60;
		break;
	case 4: z->summer = !z->summer; break;
	}
}

static void zone_page(const tv_state *st, tv_screen *o, int rows, int w)
{
	const char *items[] = { "B:cancel", "START:OK" };
	top_bar(o, rows, w, st, items, 2, "Setup", NULL);
	put_raw(o, rows, w, C_LABEL " Time zone");
	const tv_zone *z = st->zone;
	static const char *const labels[] = { "Mode", "Offset", "Hours", "Minutes", "Summer time" };
	char text[TEXT_BYTES], hours[8], minutes[8];
	snprintf(hours, sizeof(hours), "%02d", z->hours);
	snprintf(minutes, sizeof(minutes), "%02d", z->minutes);
	const char *values[] = { z->automatic ? "Auto" : "Manual", z->negative ? "UTC-" : "UTC+", hours, minutes, z->summer ? "Europe" : "Off" };
	for (int i = 0; i < (z->automatic ? 1 : 5); i++) {
		int selected = z->row == i;
		snprintf(text, sizeof(text), "%s " C_LABEL "%-12s %s%s%s", selected ? C_TITLE ">" C_RESET : " ", labels[i],
		         selected ? C_GOOD "< " : C_VALUE, values[i], selected ? " >" : "");
		put_raw(o, rows, w, text);
	}
}

/* ---------- the Leave? overlay (5.9) ---------- */

typedef char lrow[TEXT_BYTES];
#define LMAX 12
static int leave_rows(const tv_state *st, int tw, lrow *r)
{
	int n = 0, xf = st->xfers_active < 0 ? 0 : st->xfers_active, sv = st->saves_writing < 0 ? 0 : st->saves_writing;
	char line[96];
#define ADD(...) do { snprintf(r[n++], TEXT_BYTES, __VA_ARGS__); } while (0)
#define WRAP(color, ...) do { \
	snprintf(line, sizeof(line), __VA_ARGS__); \
	int off[4], ln[4], np = wrap_text(line, (int)strlen(line), tw, tw, off, ln, 4); \
	for (int i = 0; i < np && n < LMAX; i++) ADD(color "%.*s", ln[i], line + off[i]); \
} while (0)
	WRAP(C_VALUE, "%s", "Waiting for transfers / saves...");
	tv_leave_counts(line, sizeof(line), xf, sv, 0);
	if (*line) ADD(C_VALUE "%s", line);
	if (xf == 1 && st->xfer_percent >= 0) ADD(C_VALUE "%d%% copied", st->xfer_percent);
	WRAP(C_VALUE, "Hold START for %d s to leave anyway", tv_leave_secs(st->hold_ms));
	static const char *const save[] = { DEVN_MEMCARD_A " save", DEVN_MEMCARD_B " save", LW_GB_FULL " save", LW_GBA_FULL " save", "Virtual memory card" };
	if (sv && !st->save_kinds) ADD(C_WARN "Active save may be damaged");
	for (int i = 0; sv && i < TV_SAVE_COUNT; i++)
		if (st->save_kinds & (1u << i)) WRAP(C_WARN, "%s may be damaged", save[i]);
#undef WRAP
#undef ADD
	return n;
}

static void leave_page(const tv_state *st, tv_screen *o, int rows, int w)
{
	int tw = w - 1;
	lrow r[LMAX];
	int n = leave_rows(st, tw, r);
	const char *items[] = { "B:back" };
	top_bar(o, rows, w, st, items, 1, "Leave", NULL);
	for (int i = 0; i < n; i++) {
		char t[TEXT_BYTES];
		snprintf(t, sizeof(t), " %s", r[i]);
		put_raw(o, rows, w, t);
	}
}

/* the 64 column box over the page that is already in `o` */
static void leave_box(const tv_state *st, tv_screen *o, int rows, int w)
{
	int tw = 42, bw = 46, lm = (w - bw) / 2;
	lrow r[LMAX];
	int n = leave_rows(st, tw, r), total = n + 1, top = (rows - total) / 2;
	const char *col = st->saves_writing > 0 ? C_ERRBAR : C_WARNBAR;
	while (o->n < top + total && o->n < TV_MAX_ROWS) { o->row[o->n][0] = 0; o->n++; }
	for (int i = 0; i < total; i++) {
		char t[TEXT_BYTES], body[TEXT_BYTES];
		if (top + i >= TV_MAX_ROWS) break;
		if (i == 0) {
			snprintf(body, sizeof(body), "%s B:back", col);
			pad_to(body, sizeof(body), bw);
			snprintf(t, sizeof(t), "%*s%s" C_RESET, lm, "", body);
		} else {
			snprintf(body, sizeof(body), "%s", r[i - 1]);
			pad_to(body, sizeof(body), tw);
			snprintf(t, sizeof(t), "%*s" C_KEY " " C_RESET " %s" C_RESET " " C_KEY " " C_RESET, lm, "", body);
		}
		int save = o->n;
		o->n = top + i;
		put_raw(o, rows, w, t);
		o->n = save;
	}
}

/* ---------- the whole screen ---------- */

static void retry_page(const tv_state *st, tv_screen *o, int rows, int w)
{
	const char *keys[] = { "A:retry", "B:later", "X:keep" };
	top_bar(o, rows, w, st, keys, 3, "Retry save?", NULL);
	const char *text[] = { "Pending save on SD for:", st->retry_cart,
	                       "Retry replaces the current save. Use only the original cartridge.",
	                       "Keep leaves the file on SD and stops asking about it." };
	for (size_t i = 0; i < sizeof(text) / sizeof(*text); i++) {
		int off[6], len[6];
		int n = wrap_text(text[i], (int)strlen(text[i]), w > 1 ? w - 1 : 1, w > 1 ? w - 1 : 1, off, len, 6);
		for (int j = 0; j < n; j++) {
			char t[TEXT_BYTES];
			snprintf(t, sizeof(t), " %s%.*s", i == 2 ? C_WARN : C_VALUE, len[j], text[i] + off[j]);
			put_raw(o, rows, w, t);
		}
	}
}

void tv_layout(const tv_state *st, tv_screen *o)
{
	int rows = st->rows > TV_MAX_ROWS ? TV_MAX_ROWS : st->rows, w = st->cols > MAXCOLS ? MAXCOLS : st->cols;
	o->n = 0; o->log_rows = 0; o->back = 0; o->status_rows = o->status_total = o->menu_rows = o->menu_total = o->menu_sel0 = 0;
	if (rows < 1 || w < 1) return;
	int kind = tv_screen_kind(st->menu_open, st->leave_open, w, rows);
	if (kind == TV_SCR_MENU) {
		if (st->zone) zone_page(st, o, rows, w);
		else if (st->keyboard_open) keyboard_page(st, o, rows, w);
		else settings_page(st, o, rows, w);
	}
	else if (kind == TV_SCR_LEAVE_PAGE) leave_page(st, o, rows, w);
	else if (st->retry_cart && !st->leave_open) retry_page(st, o, rows, w);
	else {
		if (st->page == TV_PAGE_LOG) log_page(st, o, rows, w);
		else if (st->page == TV_PAGE_STATUS) status_page(st, o, rows, w);
		else main_page(st, o, rows, w);
		if (st->leave_open) leave_box(st, o, rows, w);
	}
	if (o->n > rows) o->n = rows;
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
	int horizontal = abs(in->stick_x) > 40 && abs(in->stick_x) >= abs(in->stick_y);
	int left = in->left || (horizontal && in->stick_x < 0);
	int right = in->right || (horizontal && in->stick_x > 0);
	if (left && !sc->prev_left) { move += page; sc->last_key = now; }
	if (right && !sc->prev_right) { move -= page; sc->last_key = now; }
	int sy = horizontal ? 0 : in->stick_y > 40 ? 1 : in->stick_y < -40 ? -1 : 0;
	if (sy) {
		int fast = in->stick_y > 90 || in->stick_y < -90;
		if (!sc->prev_stick || (int)(now - sc->next_rep) >= 0) {
			move += sy; sc->last_key = now; sc->next_rep = now + (fast ? 40 : 150);
		}
	}
	sc->prev_up = in->up; sc->prev_down = in->down; sc->prev_left = left; sc->prev_right = right;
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

unsigned tv_log_start(const char *log, unsigned len)
{
	if (len >= 2) {
		int lv = (unsigned char)log[0], cl = (unsigned char)log[1];
		if (lv >= TV_LV_INFO && lv <= TV_LV_ERR && (cl == TV_CL_NONE || (cl >= 0x10 && cl < 0x10 + 12))) return 0;      /* a whole entry from the first byte */
	}
	for (unsigned i = 0; i < len; i++) if (log[i] == '\n') return i + 1 <= len ? i + 1 : len;
	return len;
}
