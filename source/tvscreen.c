/* tvscreen.c - the TV screen as rows of text; see tvscreen.h and local/PLAN-crt-video.md (sections 5 to 5.9, 7.2).
   Plain C: no console, no globals, no allocation. Every row is at most `cols` visible characters. */
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdarg.h>
#include "tvscreen.h"

/* rows are cut to the width on purpose: a truncated snprintf here is the normal case, not a bug */
#pragma GCC diagnostic ignored "-Wformat-truncation"

#define TEXT_BYTES  1024
#define LABEL_W     8                  /* "Devices " on the main page */
#define LABEL_WS    9                  /* "Services " on the status page */
#define LOG_MIN     4

/* ---------- small pure helpers ---------- */

void tv_fmt_bits(char *out, unsigned long long bps, int spaced)
{
	if (bps > 990000000000ULL) bps = 990000000000ULL;
	unsigned long long U = 1, n = 0;
	int u;
	for (u = 0; u < 3; u++) {
		n = (bps + 50 * U) / (100 * U);
		if (n < 9950 || u == 2) break;
		U *= 1000;
	}
	static const char *const unit[3] = { "Kbps", "Mbps", "Gbps" };
	const char *sp = spaced ? " " : "";
	if (u > 2) u = 2;
	if (n == 0) snprintf(out, 12, "0%s%s", sp, "Kbps");
	else if (n < 100) snprintf(out, 12, "%u.%u%s%s", (unsigned)(n / 10), (unsigned)(n % 10), sp, unit[u]);
	else if (n < 1000) snprintf(out, 12, "%u%s%s", (unsigned)((n + 5) / 10), sp, unit[u]);
	else snprintf(out, 12, "%u%s%s", (unsigned)(((n + 50) / 100) * 10), sp, unit[u]);
}

int tv_margin_parse(const char *v, int cur)
{
	if (!v) return cur;
	while (*v == ' ' || *v == '\t') v++;
	if (!strncasecmp(v, "auto", 4) && (v[4] == 0 || v[4] == ' ' || v[4] == '\t' || v[4] == ';' || v[4] == '#' || v[4] == '\r' || v[4] == '\n')) return TV_MARGIN_AUTO;
	if (*v >= '0' && *v <= '9') { int n = atoi(v); if (n <= 15) return n; }
	return cur;
}

int tv_margin_a(int cur)
{
	static const int cycle[] = { 0, 1, 5, 10, 15 };
	if (cur < 0) return 0;
	for (int i = 0; i < 5; i++) if (cycle[i] > cur) return cycle[i];
	return TV_MARGIN_AUTO;
}

int tv_margin_step(int cur, int dir)
{
	int v = cur + (dir < 0 ? -1 : dir > 0 ? 1 : 0);
	return v < TV_MARGIN_AUTO ? TV_MARGIN_AUTO : v > 15 ? 15 : v;
}

void tv_margin_text(char *out, size_t n, int v, int pct)
{
	if (v < 0) snprintf(out, n, "auto");
	else snprintf(out, n, pct ? "%d%%" : "%d", v);
}

void tv_fmt_uptime(char *out, unsigned secs)
{
	unsigned d = secs / 86400, h = secs / 3600 % 24, m = secs / 60 % 60, s = secs % 60;
	if (d) snprintf(out, 16, "%ud %02u:%02u:%02u", d, h, m, s);
	else snprintf(out, 16, "%u:%02u:%02u", h, m, s);
}

void tv_fmt_size(char *out, long long bytes)
{
	out[0] = 0;
	if (bytes < 0) return;
	if (bytes < 1073741824LL) { snprintf(out, 16, "%u MB", (unsigned)(bytes / 1048576)); return; }
	unsigned long long tenths = (unsigned long long)bytes * 10 / 1073741824ULL;
	snprintf(out, 16, "%u.%u GB", (unsigned)(tenths / 10), (unsigned)(tenths % 10));
}

const char *tv_adapter_name(const char *n)
{
	static const char *const w6[4] = { "W6x00 (SP1)", "W6x00 (SP2)", "W6x00 (slot A)", "W6x00 (slot B)" };
	static const char *const w5[4] = { "W5500 (SP1)", "W5500 (SP2)", "W5500 (slot A)", "W5500 (slot B)" };
	static const char *const en[4] = { "ENC28J60 (SP1)", "ENC28J60 (SP2)", "ENC28J60 (slot A)", "ENC28J60 (slot B)" };
	if (!n || !n[0] || !n[1]) return "Network adapter";
	if (n[0] == 'e' && n[1] == 'n') return "Broadband Adapter";
	int k = n[1] == '1' ? 0 : n[1] == '2' ? 1 : n[1] == 'A' ? 2 : n[1] == 'B' ? 3 : -1;
	if (k < 0) return "Network adapter";
	if (n[0] == 'w') return w6[k];
	if (n[0] == 'W') return w5[k];
	if (n[0] == 'E') return en[k];
	return "Network adapter";
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int has_word(const char *low, const char *w) { return strstr(low, w) != NULL; }

int tv_log_level(const char *line)
{
	static const char *const err[] = { "fail", "error", "could not", "cannot", "can't", "not work", "aborted", "refused", "half written", "taken out during" };
	static const char *const warn[] = { "warning", "password rejected", "wrong password", "retried", "recovered from backup", "restored from backup", "nearly full", "unfinished" };
	char low[TEXT_BYTES];
	size_t i = 0;
	if (line && !strncmp(line, "Update", 6)) return TV_LV_INFO;       /* update lines are never counted, whatever words they hold (5.1) */
	for (; line && line[i] && i < sizeof(low) - 1; i++) low[i] = (char)lower((unsigned char)line[i]);
	low[i] = 0;
	for (unsigned k = 0; k < sizeof(err) / sizeof(err[0]); k++) if (has_word(low, err[k])) return TV_LV_ERR;
	for (unsigned k = 0; k < sizeof(warn) / sizeof(warn[0]); k++) if (has_word(low, warn[k])) return TV_LV_WARN;
	return TV_LV_INFO;
}

int tv_line_level(int level, int client, const char *line)
{
	if (level) return level;
	if (client != TV_CL_NONE) return TV_LV_INFO;
	return tv_log_level(line);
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

int tv_leave_key(tv_leave_ctx *c, int start_down, int a_down, int other_down, int start_held, unsigned now, int xf, int sv)
{
	if (!c->open) {
		if (!start_down) return TV_LK_NONE;
		if (tv_leave_step(0, xf, sv) == TV_LEAVE_NOW) return TV_LK_EXIT;
		c->open = 1; c->wait = 0; c->armed = 0; c->since = 0; c->cancel_until = 0;
		return TV_LK_REDRAW;
	}
	if (!start_held) {
		c->armed = 1;                                                     /* the press that opened the overlay never counts: only the next one starts the hold */
		if (c->since) { c->since = 0; c->cancel_until = now + 2000; }
	} else if (c->armed && !c->since) c->since = now ? now : 1;
	int hold = c->since ? (int)(now - c->since) : 0;
	switch (tv_leave_step(hold, xf, sv)) {
	case TV_LEAVE_GO:
		c->open = 0; c->since = 0;
		return TV_LK_EXIT_FORCE;
	case TV_LEAVE_NOW:
		c->since = 0; c->armed = 0;
		if (c->wait || start_down) { c->open = 0; return TV_LK_EXIT; }
		break;
	default: break;
	}
	if (a_down) c->wait = 1;
	else if (other_down) { c->open = 0; c->wait = 0; c->since = 0; return TV_LK_REDRAW; }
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

/* ---------- the top bar ---------- */

void tv_title_row(char *out, size_t n, const tv_state *st, int w)
{
	char up[16], dn[16], left[64], right[64];
	int spaced = w >= 64;
	tv_fmt_bits(up, st->up_bps, spaced);
	tv_fmt_bits(dn, st->down_bps, spaced);
	/* two fixed width fields: the arrows and the units never move, the number is right aligned inside its field (8 characters "888 Kbps" at 64 columns, 7 characters "888Kbps" in the tight modes) */
	int fw = spaced ? 8 : 7;
	snprintf(right, sizeof(right), TV_UP "%s%*s " TV_DOWN "%s%*s", spaced ? " " : "", fw, up, spaced ? " " : "", fw, dn);
	snprintf(left, sizeof(left), "gcremote v%s%s", st->version ? st->version : "", st->build_mark ? st->build_mark : "");
	if ((int)strlen(left) + 1 + (int)strlen(right) > w) snprintf(left, sizeof(left), "gcremote");
	int lr = (int)strlen(left), rr = (int)strlen(right);
	if (lr + 1 + rr > w) { snprintf(out, n, C_TITLE "%s", left); }
	else snprintf(out, n, C_TITLE "%s%*s%s", left, w - lr - rr, "", right);
	pad_to(out, n, w);
}

/* The key legend is RIGHT aligned to the end of the bar on every page (item 14): the page name (or the status text) at the left, dropped when the legend needs the room. `legend`
 * holds colour codes, `llen` is its visible length. Keys come in the same order everywhere: the page's own keys first, then Y:settings, START or B last; the items of a legend are
 * separated by two spaces from 64 columns, by one in the tight modes (gap()). */
static void legend_bar(char *out, size_t n, int w, const char *left, const char *legend, int llen)
{
	int ll = (int)strlen(left);
	if (left[0] && ll + 1 + llen <= w) snprintf(out, n, C_KEY "%s%*s%s", left, w - ll - llen, "", legend);
	else snprintf(out, n, C_KEY "%*s%s", w - llen > 0 ? w - llen : 0, "", legend);
	pad_to(out, n, w);
}

/* page bar: left text, then the first right part that fits with one space between; exactly w wide */
static void page_bar(char *out, size_t n, int w, const char *left, const char *const *rights, int nr)
{
	const char *r = "";
	for (int i = 0; i < nr; i++) if ((int)strlen(left) + 1 + (int)strlen(rights[i]) <= w) { r = rights[i]; break; }
	if (r[0]) snprintf(out, n, C_KEY "%s%*s%s", left, w - (int)strlen(left) - (int)strlen(r), "", r);
	else snprintf(out, n, C_KEY "%s", left);
	pad_to(out, n, w);
}

static void top_bar(tv_screen *o, int rows, int w, const tv_state *st, const char *left, const char *const *rights, int nr)
{
	char t[TEXT_BYTES];
	tv_title_row(t, sizeof(t), st, w);
	put_raw(o, rows, w, t);
	page_bar(t, sizeof(t), w, left, rights, nr);
	put_raw(o, rows, w, t);
}

/* ---------- log entries (rule L) ---------- */

typedef struct { int level, proto, num; char text[TEXT_BYTES]; int np, off[128], ln[128]; } ent;

/* reads one ring entry [p, p + len): the two prefix bytes, the sanitised text, the service tag, the pieces */
static void ent_load(ent *e, const char *p, int len, int w)
{
	e->level = TV_LV_INFO; e->proto = 0; e->num = 0;
	int cl = TV_CL_NONE;
	if (len >= 2 && (unsigned char)p[0] >= 1 && (unsigned char)p[0] <= 3 && ((unsigned char)p[1] == TV_CL_NONE || ((unsigned char)p[1] >= 0x10 && (unsigned char)p[1] < 0x1c))) {
		e->level = (unsigned char)p[0]; cl = (unsigned char)p[1];
		p += 2; len -= 2;
	}
	if (len > (int)sizeof(e->text) - 1) len = (int)sizeof(e->text) - 1;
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
static void emit_log(tv_screen *o, int rows, int w, const char *log, int end, int area, int *shown)
{
	static const int MAXE = 64;
	int st[64], en[64], ne = 0, sum = 0, e_end = end;
	ent e;
	*shown = 0;
	if (area <= 0 || end <= 0) return;
	while (e_end > 0 && sum < area && ne < MAXE) {
		int s = entry_start(log, e_end);
		ent_load(&e, log + s, e_end - s, w);
		st[ne] = s; en[ne] = e_end; ne++;
		sum += e.np;
		e_end = s > 0 ? s - 1 : 0;
	}
	int skip = sum > area ? sum - area : 0;
	*shown = ne;
	for (int i = ne - 1; i >= 0; i--) {
		ent_load(&e, log + st[i], en[i] - st[i], w);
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

static int shown_folder(const tv_state *st, int i) { return !st->folders[i].unformatted; }

/* the gap between the items of a line (Devices names, Clients squares, key line items): two spaces from 64 columns, one in the tight 32 / 36 column modes */
static int gap(int w) { return w >= 64 ? 2 : 1; }
#define SEP(w) ((w) >= 64 ? "  " : " ")

/* the Devices block: names greedy on rows of w - 8 characters, at most maxrows rows, the last ending in "+N more" when names are left */
static int devices_block(const tv_state *st, int w, int maxrows, char out[][TV_ROW_BYTES], int cap)
{
	int nf = st->nfolders > TV_MAX_FOLDERS ? TV_MAX_FOLDERS : st->nfolders, avail = w - LABEL_W, sep = gap(w);
	int idx[TV_MAX_FOLDERS], n = 0;
	for (int i = 0; i < nf; i++) if (shown_folder(st, i)) idx[n++] = i;
	if (maxrows > cap) maxrows = cap;
	if (n == 0) { snprintf(out[0], TV_ROW_BYTES, C_DIM "Devices " C_DIM "none"); return 1; }
	int rowstart[8] = { 0 }, nr = 1, used = 0, i;
	int len[TV_MAX_FOLDERS];
	for (i = 0; i < n; i++) {
		int l = (int)strlen(st->folders[idx[i]].name);
		if (l > 10) l = 10;
		len[i] = l + (st->folders[idx[i]].busy ? 1 : 0) + (st->folders[idx[i]].start ? 1 : 0);      /* the start card mark costs one cell, on that name only */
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
			const tv_folder *f = &st->folders[idx[k]];
			addf(t, sizeof(t), "%s%s%.10s%s%s", k > from ? SEP(w) : "", f->busy ? C_WARN : C_GOOD, f->name, f->busy ? "*" : "", f->start ? C_VALUE "*" : "");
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

/* the home page bar (item 14): `Home` at the left when there is room (36 columns and up), the legend `X:status  Y:settings  START:exit` right aligned (30 characters, 32 from 64 columns:
 * two spaces between the items); the blinking frame sits behind X:status (5.8) */
static void key_line(const tv_state *st, int w, char *out, size_t n)
{
	const char *frame = "";
	if (st->blink && st->err_new) frame = C_FRAME_ERR;
	else if (st->blink && st->warn_new) frame = C_FRAME_WARN;
	const char *sep = w >= 64 ? "  " : " ";
	char legend[256];
	if (frame[0]) snprintf(legend, sizeof(legend), "%sX:status" C_KEY "%sY:settings%sSTART:exit", frame, sep, sep);
	else snprintf(legend, sizeof(legend), "X:status%sY:settings%sSTART:exit", sep, sep);
	legend_bar(out, n, w, "Home", legend, 8 + 2 * (int)strlen(sep) + 10 + 10);
}

static void notice_row(const tv_state *st, int w, char *out, size_t n)
{
	char text[96];
	snprintf(text, sizeof(text), "Update %s available", st->update_tag);
	if ((int)strlen(text) > w) snprintf(text, sizeof(text), "Update %s avail", st->update_tag);
	snprintf(out, n, C_NOTICE "%s", text);
	pad_to(out, n, w);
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
	if (st->smb) {
		const char *name = (st->dhcp && st->netbios) ? host : ip;
		int need = LABEL_W + 2 + (int)strlen(name) + 1 + 8;
		if (need <= w) snprintf(out[n++], TV_ROW_BYTES, C_DIM "SMB     " C_VALUE "\\\\%s\\gamecube", name);
		else snprintf(out[n++], TV_ROW_BYTES, C_VALUE "\\\\%s\\gamecube", name);
	}
	if (st->ftp) snprintf(out[n++], TV_ROW_BYTES, C_DIM "FTP     " C_VALUE "ftp://%s", ip);
	if (st->ssh && st->ssh_state >= 0) snprintf(out[n++], TV_ROW_BYTES, C_DIM "SSH     " C_VALUE "gamecube@%s", ip);
	if (!st->smb && !st->ftp && !st->ssh) {
		snprintf(out[n++], TV_ROW_BYTES, C_DIM "Address " C_VALUE "%s", ip);
		snprintf(out[n++], TV_ROW_BYTES, C_WARN "All services off (Y:settings)");
	}
	return n;
}

static void main_page(const tv_state *st, tv_screen *o, int rows, int w)
{
	char net[6][TV_ROW_BYTES], dev[4][TV_ROW_BYTES], cl[TV_ROW_BYTES], t[TEXT_BYTES];
	/* nothing moves (item 10): the notice row is always there (blank without an update) and the Devices block always has the same number of rows (2, 1 from 64 columns, where six
	 * names fit one row; blank rows when there are fewer), so a card coming or going or an update coming never shifts the rows below */
	int dev_rows = w >= 64 ? 1 : 2;
	int nn = net_block(st, w, net, 6), nd = devices_block(st, w, dev_rows, dev, 4);
	while (nd < dev_rows) dev[nd++][0] = 0;
	int have_notice = st->update_tag && st->update_tag[0] && !st->update_hidden;
	int have_cl = clients_block(st, w, cl, sizeof(cl)), host_row = st->net_ready;
	/* fitting rule: while fewer than LOG_MIN log rows are left, D2 no Clients row, D3 no Host row (the notice row and the devices rows are fixed) */
	for (int step = 0; step < 4; step++) {
		int used = 2 + 1 + nn + nd + (have_cl ? 1 : 0) + 1;
		if (rows - used >= LOG_MIN || step == 3) break;
		if (step == 1) have_cl = 0;
		else if (step == 2 && host_row && nn > 0) { memmove(net[0], net[1], (size_t)(nn - 1) * TV_ROW_BYTES); nn--; host_row = 0; }
	}
	key_line(st, w, t, sizeof(t));
	char tt[TEXT_BYTES];
	tv_title_row(tt, sizeof(tt), st, w);
	put_raw(o, rows, w, tt);
	put_raw(o, rows, w, t);
	if (have_notice) { notice_row(st, w, t, sizeof(t)); put_raw(o, rows, w, t); }
	else put_raw(o, rows, w, "");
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
	emit_log(o, rows, w, st->log ? st->log : "", len, area, &shown);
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
	const char *log = st->log ? st->log : "", *hash = st->git_hash ? st->git_hash : "";
	int len = log_len(log), total = log_entries(log, len), area = rows - 2;
	if (area < 0) area = 0;
	/* how many entries from the oldest fit the page: the most that can be scrolled back is the rest */
	int k = 0, sum = 0;
	for (int p = 0; p < len;) {
		int e = p;
		while (e < len && log[e] != '\n') e++;
		ent x;
		ent_load(&x, log + p, e - p, w);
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
	emit_log(o, rows, w, log, end, area, &shown);
	int a = b - shown + 1;
	if (a < 1) a = 1;
	char left[96], l1[96], l2[96], l3[96], t[TEXT_BYTES];
	const char *right = "B:back";
	if (!total) snprintf(left, sizeof(left), "Log empty");
	else {
		snprintf(l1, sizeof(l1), "Log %s  lines %d-%d of %d", hash, a, b, total);
		snprintf(l2, sizeof(l2), "Log %s %d-%d/%d", hash, a, b, total);
		snprintf(l3, sizeof(l3), "Log %d-%d/%d", a, b, total);
		const char *wide_r = "D-pad:lines  L/R:pages  B:back", *tight_r = "D-pad:lines L/R:pages B:back", *lr = w >= 64 ? wide_r : tight_r;
		if (hash[0] && (int)strlen(l1) + 1 + (int)strlen(lr) <= w) { snprintf(left, sizeof(left), "%s", l1); right = lr; }
		else if (hash[0] && (int)strlen(l2) + 1 + 6 <= w) snprintf(left, sizeof(left), "%s", l2);
		else snprintf(left, sizeof(left), "%s", l3);
	}
	tv_title_row(t, sizeof(t), st, w);
	put_at(o, rows, w, 0, t);
	page_bar(t, sizeof(t), w, left, &right, 1);
	put_at(o, rows, w, 1, t);
	o->log_rows = area; o->back = back;
}

/* ---------- the status page (5.7) ---------- */

static void count_part(char *out, size_t n, unsigned c, const char *one, const char *many)
{
	if (c > 9999) snprintf(out, n, "9999+ %s", many);
	else snprintf(out, n, "%u %s", c, c == 1 ? one : many);
}

static void blank_row(sink *s, int blanks) { if (blanks) sput(s, ""); }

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

#define STATUS_DEV_ROWS 6

static void status_body(const tv_state *st, sink *s, int blanks)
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
			if (!text || !text[0]) { sputf(s, "%s" C_DIM "none", label); sput(s, ""); continue; }
			char stamp[24];
			tv_fmt_uptime(stamp, secs);
			int off[8], ln[8], first = w - LABEL_WS - (int)strlen(stamp) - 1, np = wrap_text(text, (int)strlen(text), first > 1 ? first : 1, w - LABEL_WS, off, ln, 8);
			sputf(s, "%s" C_DIM "%s %s%.*s", label, stamp, col, ln[0], text + off[0]);
			if (np > 1) { int l2 = ln[1]; if (np > 2 && l2 > w - LABEL_WS - 3) l2 = w - LABEL_WS - 3; sputf(s, "         %s%.*s%s", col, l2 > 0 ? l2 : 0, text + off[1], np > 2 ? "..." : ""); }
			else sput(s, "");
		}
		/* one row, always: the unfinished save is cut to the row (nothing moves when it comes or goes, item 10) */
		if (st->save_note && st->save_note[0]) sputf(s, C_DIM "Saves    " C_WARN "unfinished: %.*s", w - LABEL_WS - 12 > 0 ? w - LABEL_WS - 12 : 0, st->save_note);
		else if (st->saves_writing > 0) sputf(s, C_DIM "Saves    " C_WARN "writing now");
		else sputf(s, C_DIM "Saves    " C_VALUE "none pending");
	}
	blank_row(s, blanks);
	/* devices */
	{
		int nf = st->nfolders > TV_MAX_FOLDERS ? TV_MAX_FOLDERS : st->nfolders, pad = 0, first_idx = s->idx;
		int any_start = 0;
		for (int i = 0; i < nf; i++) { int l = (int)strlen(st->folders[i].name); if (l > 10) l = 10; if (st->folders[i].busy) l++; if (st->folders[i].start) { l++; any_start = 1; } if (l > pad) pad = l; }
		if (pad > 12) pad = 12;
		if (nf == 0) sputf(s, C_DIM "Devices  " C_DIM "none");
		for (int i = 0; i < nf; i++) {
			const tv_folder *f = &st->folders[i];
			const char *label = i == 0 ? C_DIM "Devices  " : C_DIM "         ";
			int room = w - LABEL_WS - pad - 1;
			char nm[16];
			snprintf(nm, sizeof(nm), "%.10s%s%s", f->name, f->busy ? "*" : "", f->start ? "*" : "");
			if (f->unformatted) {
				const char *word = "not formatted";
				if (LABEL_WS + pad + 1 + 13 <= w) sputf(s, "%s" C_WARN "%-*s %s", label, pad, nm, word);
				else if (LABEL_WS + (int)strlen(nm) + 1 + 13 <= w) sputf(s, "%s" C_WARN "%s %s", label, nm, word);
				else { sputf(s, "%s" C_WARN "%s", label, nm); sputf(s, "           " C_WARN "%s", word); }
			} else if (f->busy) {
				sputf(s, "%s" C_WARN "%-*s " C_WARN "busy", label, pad, nm);
			} else {
				char det[96], size[24], tot[24];
				det[0] = 0;
				if (f->note && f->note[0]) snprintf(det, sizeof(det), "ok %s", f->note);
				else if (f->blocks > 0) {                                     /* a memory card: `ok 2043 blocks, 1.9 MB free`, shorter while it does not fit */
					char l1[64], l2[64], l3[64], l2b[64];
					unsigned long long tenths = f->free_bytes >= 0 ? (unsigned long long)f->free_bytes * 10 / 1048576ULL : 0;
					snprintf(l1, sizeof(l1), "ok %d blocks, %u.%u MB free", f->blocks, (unsigned)(tenths / 10), (unsigned)(tenths % 10));
					snprintf(l2, sizeof(l2), "ok %u.%u MB free", (unsigned)(tenths / 10), (unsigned)(tenths % 10));
					snprintf(l3, sizeof(l3), "ok %d blocks", f->blocks);
					snprintf(l2b, sizeof(l2b), "ok %u.%u MB", (unsigned)(tenths / 10), (unsigned)(tenths % 10));
					if (f->free_bytes < 0) snprintf(det, sizeof(det), "%s", (int)strlen(l3) <= room ? l3 : "ok");
					else snprintf(det, sizeof(det), "%s", (int)strlen(l1) <= room ? l1 : (int)strlen(l2) <= room ? l2 : (int)strlen(l2b) <= room ? l2b : "ok");
				}
				else if (f->free_bytes >= 0 || f->total_bytes > 0) {          /* an SD card: `ok 29.8 GB, 12.4 GB free`, then `ok 12.4 GB free`, `ok 12.4 GB`, `ok` */
					char l1[64], l2[64], l3[64];
					tv_fmt_size(size, f->free_bytes);
					tv_fmt_size(tot, f->total_bytes);
					snprintf(l1, sizeof(l1), "ok %s, %s free", tot, size);
					snprintf(l2, sizeof(l2), "ok %s free", size);
					snprintf(l3, sizeof(l3), "ok %s", f->free_bytes >= 0 ? size : tot);
					if (f->free_bytes < 0) snprintf(det, sizeof(det), "%s", (int)strlen(l3) <= room ? l3 : "ok");           /* the size is known before the first free space read has finished */
					else if (f->total_bytes > 0 && (int)strlen(l1) <= room) snprintf(det, sizeof(det), "%s", l1);
					else snprintf(det, sizeof(det), "%s", (int)strlen(l2) <= room ? l2 : (int)strlen(l3) <= room ? l3 : "ok");
				} else snprintf(det, sizeof(det), "ok");
				if ((int)strlen(det) > room && room > 0) det[room] = 0;
				sputf(s, "%s" C_GOOD "%-*s " C_VALUE "%s", label, pad, nm, det);
			}
		}
		/* the block always takes the rows of the most devices that can be there at once (one per slot: flippy or gcloader, slot A, slot B, serial port 2, disc, the GBA), so a
		 * card coming or going does not move the rows below (item 10) */
		for (int k = s->idx - first_idx; k < STATUS_DEV_ROWS; k++) sput(s, "");
		/* what the `*` after a name means: one row, always there (blank without a start card) */
		if (any_start) sputf(s, C_DIM "         " C_VALUE "*" C_DIM " %s", w >= 64 ? "start card (settings, backups)" : "start card");
		else sput(s, "");
	}
	blank_row(s, blanks);
	/* services */
	{
		svc_item it[5], alt[5];
		int n = 0, na = 0;
		for (int pass = 0; pass < 2; pass++) {
			svc_item *x = pass ? alt : it;
			int *c = pass ? &na : &n;
			const char *ssh_name = pass ? "SSH/SFTP/SCP" : "SSH";
			if (st->ftp) { if (st->net_ready) svc_add(x, c, C_FTP, "FTP on %d/%d", st->ftp_n, st->ftp_max); else svc_add(x, c, C_FTP, "FTP on"); }
			else svc_add(x, c, C_DIM, "FTP off");
			if (!st->ssh) svc_add(x, c, C_DIM, "SSH off");
			else if (st->ssh_state < 0) svc_add(x, c, C_WARN, "SSH failed");
			else if (st->net_ready) svc_add(x, c, C_SSH, "%s on %d/%d", ssh_name, st->ssh_n, st->ssh_max);
			else svc_add(x, c, C_SSH, "%s on", ssh_name);
			if (st->smb) { if (st->net_ready) svc_add(x, c, C_SMB, "SMB on %d/%d", st->smb_n, st->smb_max); else svc_add(x, c, C_SMB, "SMB on"); }
			else svc_add(x, c, C_DIM, "SMB off");
			svc_add(x, c, st->netbios ? C_VALUE : C_DIM, st->netbios ? "NetBIOS on" : "NetBIOS off");
		}
		int total = 0;
		for (int i = 0; i < na; i++) total += alt[i].len + (i ? 2 : 0);
		svc_item *use = total <= w - LABEL_WS ? alt : it;
		int cnt = use == alt ? na : n, used = 0;
		char row[TEXT_BYTES];
		snprintf(row, sizeof(row), C_DIM "Services ");
		int first = 1;
		for (int i = 0; i < cnt; i++) {
			int after = used + (used ? 2 : 0) + use[i].len;
			if (used && after > w - LABEL_WS) { sput(s, row); snprintf(row, sizeof(row), C_DIM "         "); used = 0; after = use[i].len; first = 1; }
			addf(row, sizeof(row), "%s%s", used ? C_DIM "  " : "", use[i].text);
			used = after;
			(void)first;
		}
		sput(s, row);
		{
			const char *tag = st->update_latest && st->update_latest[0] ? st->update_latest : NULL;
			char u[96], tagbuf[48];
			if (!tag) { snprintf(tagbuf, sizeof(tagbuf), "v%s", st->version ? st->version : ""); tag = tagbuf; }
			if (st->update_tag && st->update_tag[0]) snprintf(u, sizeof(u), "%s available", st->update_tag);
			else if (st->update_mode == 0) snprintf(u, sizeof(u), "off");
			else {
				const char *mode = st->update_mode == 2 ? "auto" : "prompt";
				if (st->update_check == 0 && !(st->update_latest && st->update_latest[0])) snprintf(u, sizeof(u), "%s, not checked yet", mode);
				else if (st->update_check == 2 && !(st->update_latest && st->update_latest[0])) snprintf(u, sizeof(u), "%s, no release found", mode);
				else if (st->update_check < 0 && !(st->update_latest && st->update_latest[0])) snprintf(u, sizeof(u), "%s, check failed", mode);
				else if (st->update_newer) snprintf(u, sizeof(u), "%s, %s pending", mode, tag);
				else snprintf(u, sizeof(u), "%s, latest %s", mode, tag);
			}
			sputf(s, C_DIM "Update   " C_VALUE "%.*s", w - LABEL_WS > 0 ? w - LABEL_WS : 0, u);
		}
	}
	blank_row(s, blanks);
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
	blank_row(s, blanks);
	/* about */
	{
		char up[24], text[96];
		tv_fmt_uptime(up, st->uptime_s);
		sputf(s, C_DIM "Version  " C_VALUE "v%s%s (%s)", st->version ? st->version : "", st->build_mark ? st->build_mark : "", st->git_hash ? st->git_hash : "");
		sputf(s, C_DIM "Uptime   " C_VALUE "%s", up);
		const char *card = st->conf_card ? st->conf_card : "";
		int room = w - LABEL_WS;
		const char *col = C_VALUE;
		if (st->conf_src == TV_CONF_LOADED) {
			snprintf(text, sizeof(text), "config.ini on %s", card);
			if ((int)strlen(text) > room) snprintf(text, sizeof(text), "on %s", card);
		} else if (st->conf_src == TV_CONF_RESTORED) {
			snprintf(text, sizeof(text), "config.ini restored, on %s", card);
			if ((int)strlen(text) > room) snprintf(text, sizeof(text), "restored, on %s", card);
		} else if (st->conf_src == TV_CONF_FIRST) snprintf(text, sizeof(text), "defaults, first start");
		else { snprintf(text, sizeof(text), "defaults, no card"); col = C_WARN; }
		sputf(s, C_DIM "Config   %s%.*s", col, room > 0 ? room : 0, text);
		{                                                                      /* what gcremote was started with, cut in the middle when it does not fit */
			const char *lp = st->launch_path && st->launch_path[0] ? st->launch_path : "unknown";
			int ll = (int)strlen(lp);
			if (room <= 0) sputf(s, C_DIM "Started  ");
			else if (ll <= room) sputf(s, C_DIM "Started  " C_VALUE "%s", lp);
			else if (room < 6) sputf(s, C_DIM "Started  " C_VALUE "%.*s", room, lp);
			else { int keep = room - 3, head = keep - keep / 2, tail = keep / 2; sputf(s, C_DIM "Started  " C_VALUE "%.*s..." "%s", head, lp, lp + ll - tail); }
		}
	}
}

static void status_page(const tv_state *st, tv_screen *o, int rows, int w)
{
	int A = rows - 2;
	if (A < 0) A = 0;
	sink s = { o, rows, w, 0, 0, 0 };
	status_body(st, &s, 0);
	int T = s.idx, blanks = T + 4 <= A, top = 0;
	if (blanks) T += 4;
	if (T > A) { top = st->top < 0 ? 0 : st->top; if (top > T - A) top = T - A; }
	char left[48];
	if (T > A) snprintf(left, sizeof(left), "Status %d-%d/%d", top + 1, top + A, T);
	else snprintf(left, sizeof(left), "Status");
	static const char *const rights[5] = { "X:log Z:clear Y:settings B:back", "X:log Z:clear B:back", "Z:clear B:back", "X:log B:back", "B:back" },
	                         *const rights_wide[5] = { "X:log  Z:clear  Y:settings  B:back", "X:log  Z:clear  B:back", "Z:clear  B:back", "X:log  B:back", "B:back" };
	top_bar(o, rows, w, st, left, w >= 64 ? rights_wide : rights, 5);
	sink out = { o, rows, w, top, A, 0 };
	status_body(st, &out, blanks);
	o->status_rows = A; o->status_total = T;
}

/* ---------- the settings page (7.2) ---------- */

/* The settings page has fixed regions so nothing moves when a message or the update offer comes or goes (item 10): below the bar the message rows (blank when there is no message;
 * 1 row from 53 columns, 2 below: the longest message is 52 characters) and the Install row slot (blank when no update is offered); then the scrolling body, the items. */
static int settings_msg_rows(int w) { return w >= 53 ? 1 : 2; }
static int settings_help_rows(int w) { return w >= 64 ? 1 : 2; }       /* the longest help line is 60 characters with its key name */

static void settings_body(const tv_state *st, sink *s, int blanks)
{
	int w = s->w, sel = st->menu_sel, row = st->update_tag && st->update_tag[0] ? 1 : 0, wide = w >= 53;
	int n = st->menu_n > TV_MENU_MAX ? TV_MENU_MAX : st->menu_n;
	char t[TEXT_BYTES];
	for (int i = 0; i < n; i++, row++) {
		const tv_menu_item *m = &st->menu[i];
		const char *mark = sel == row ? C_TITLE ">" C_RESET : " ";
		const char *label = wide ? m->label : (m->short_label && m->short_label[0] ? m->short_label : m->label);
		char val[64];
		if (m->text) snprintf(val, sizeof(val), C_VALUE "%s", m->text);
		else snprintf(val, sizeof(val), "%s", m->on ? C_GOOD "on" : C_DIM "off");
		if (wide) snprintf(t, sizeof(t), "%s " C_LABEL "%-36.36s " "%s%s", mark, label, val, m->changed ? C_WARN "  (changed)" : "");
		else snprintf(t, sizeof(t), "%s " C_LABEL "%-24.24s " "%s%s", mark, label, val, m->changed ? C_WARN " *" : "");
		sput(s, t);
	}
	sputf(s, "%s " C_VALUE "%s", sel == row ? C_TITLE ">" C_RESET : " ", st->menu_restart ? "Save and restart" : "Save");       /* says what will happen with the changes made now */
	blank_row(s, blanks);
	const char *ver = st->version ? st->version : "", *mark = st->build_mark ? st->build_mark : "", *build = st->git_hash ? st->git_hash : "";
	int room = w - 12 - (int)strlen(ver) - (int)strlen(mark);
	if (room >= (int)strlen("  (build )") + (int)strlen(build)) sputf(s, C_LABEL " Version   " C_VALUE "v%s%s" C_DIM "  (build %s)", ver, mark, build);
	else if (room >= (int)strlen(" ()") + (int)strlen(build)) sputf(s, C_LABEL " Version   " C_VALUE "v%s%s" C_DIM " (%s)", ver, mark, build);
	else sputf(s, C_LABEL " Version   " C_VALUE "v%s%s", ver, mark);
	const char *key = st->ssh ? (st->ssh_key ? st->ssh_key : "") : "SSH is off";
	int kl = (int)strlen(key);
	if (11 + kl <= w) sputf(s, C_LABEL " SSH key   " C_DIM "%s", key);
	else {
		sputf(s, C_LABEL " SSH key");
		for (int i = 0; i < 2 && i * (w - 1) < kl; i++) sputf(s, " " C_DIM "%.*s", w - 1, key + i * (w - 1));
	}
}

static void settings_page(const tv_state *st, tv_screen *o, int rows, int w)
{
	int mr = settings_msg_rows(w), fixed = mr + 1, offer = st->update_tag && st->update_tag[0];
	int hr = settings_help_rows(w), foot = hr + 1;                  /* the help line of the highlighted row and the footer line sit at the bottom, fixed */
	int A = rows - 2 - fixed - foot;
	if (A < 0) A = 0;
	sink s = { o, rows, w, 0, 0, 0 };
	settings_body(st, &s, 0);
	int T = s.idx, blanks = 0, top = 0;
	if (T + 2 <= A) { blanks = 1; T += 2; }
	if (T > A) { top = st->menu_top < 0 ? 0 : st->menu_top; if (top > T - A) top = T - A; }
	char left[48], bar[TEXT_BYTES], t[TEXT_BYTES];
	if (T > A) snprintf(left, sizeof(left), "Settings %d-%d/%d", top + 1, top + A, T);
	else snprintf(left, sizeof(left), "Settings");
	/* the START item is as wide as its longest form, so B:back never moves when the text changes between `save` and `save and restart` (item 11) */
	char t0[96], t0w[96];
	snprintf(t0, sizeof(t0), "A:change %-22s B:back", st->menu_restart ? "START:save and restart" : "START:save");
	snprintf(t0w, sizeof(t0w), "A:change  %-22s  B:back", st->menu_restart ? "START:save and restart" : "START:save");
	const char *const tail[4] = { t0, "A:change START:save B:back", "A:change B:back", "B:back" },
	           *const tail_wide[4] = { t0w, "A:change  START:save  B:back", "A:change  B:back", "B:back" };
	page_bar(bar, sizeof(bar), w, left, w >= 64 ? tail_wide : tail, 4);
	tv_title_row(t, sizeof(t), st, w);
	put_raw(o, rows, w, t);
	put_raw(o, rows, w, bar);
	{                                                           /* the message rows: always there, blank without a message */
		int off[8], ln[8], n = 0;
		if (st->menu_msg && st->menu_msg[0]) n = wrap_text(st->menu_msg, (int)strlen(st->menu_msg), w - 1, w - 1, off, ln, 8);
		for (int i = 0; i < mr; i++) {
			if (i < n) { snprintf(t, sizeof(t), " " C_WARN "%.*s", ln[i], st->menu_msg + off[i]); put_raw(o, rows, w, t); }
			else put_raw(o, rows, w, "");
		}
	}
	{                                                           /* the Install row slot */
		if (!offer) put_raw(o, rows, w, "");
		else {
			const char *mark = st->menu_sel == 0 ? C_TITLE ">" C_RESET : " ";
			if (st->update_ask) snprintf(t, sizeof(t), "%s " C_NOTICE "A again to install, B cancels", mark);
			else snprintf(t, sizeof(t), "%s " C_VALUE "Install %s available", mark, st->update_tag);
			put_raw(o, rows, w, t);
		}
	}
	sink out = { o, rows, w, top, A, 0 };
	settings_body(st, &out, blanks);
	o->menu_rows = A; o->menu_total = T;
	while (o->n < rows - foot && o->n < TV_MAX_ROWS) put_raw(o, rows, w, "");     /* the body may be shorter than its area: the bottom lines stay at the bottom */
	{
		const tv_menu_item *m = NULL;
		int n = st->menu_n > TV_MENU_MAX ? TV_MENU_MAX : st->menu_n, it = st->menu_sel - (offer ? 1 : 0);
		const char *key = "", *help = "";
		if (offer && st->menu_sel == 0) { key = "update"; help = "install the newer release now"; }
		else if (it >= 0 && it < n) { m = &st->menu[it]; key = m->key ? m->key : ""; help = m->help ? m->help : ""; }
		else if (it == n) { key = "Save"; help = st->menu_restart ? "write config.ini and restart" : "write config.ini"; }
		char full[TEXT_BYTES];
		int off[8], ln[8], np = 0;
		snprintf(full, sizeof(full), "%s%s%s", key, key[0] && help[0] ? ": " : "", help);
		if (full[0]) np = wrap_text(full, (int)strlen(full), w - 1, w - 1, off, ln, 8);
		int kl = (int)strlen(key);
		for (int i = 0; i < hr; i++) {
			if (i >= np) { put_raw(o, rows, w, ""); continue; }
			int k0 = off[i] < kl ? (kl < off[i] + ln[i] ? kl - off[i] : ln[i]) : 0;      /* the part of the row that is still the key name */
			snprintf(t, sizeof(t), " " C_LABEL "%.*s" C_DIM "%.*s", k0, full + off[i], ln[i] - k0, full + off[i] + k0);
			put_raw(o, rows, w, t);
		}
		put_raw(o, rows, w, C_DIM " More settings: config.ini");
	}
	o->menu_sel0 = offer ? -1 : 0;                              /* the body row of the first row the cursor can stop on (-1: the Install row above the body) */
}

/* ---------- the Leave? overlay (5.9) ---------- */

enum { LK_NORMAL, LK_RUN, LK_O1, LK_O2, LK_PARA, LK_O3, LK_BAR, LK_PROMPT, LK_AKEY, LK_BKEY };
typedef struct { int kind; char t[TEXT_BYTES]; } lrow;
#define LMAX 24

/* the rows of the overlay for a text width tw; box = the 64 column box (adds the B row) */
static int leave_rows(const tv_state *st, int tw, int box, lrow *r)
{
	int n = 0, xf = st->xfers_active < 0 ? 0 : st->xfers_active, sv = st->saves_writing < 0 ? 0 : st->saves_writing;
	int wait = st->leave_open == 2;
	tv_leave_state state = tv_leave_step(st->hold_ms, xf, sv);
	char t[TEXT_BYTES];
#define ADD(k, ...) do { if (n < LMAX) { r[n].kind = (k); snprintf(r[n].t, sizeof(r[n].t), __VA_ARGS__); n++; } } while (0)
	if (state == TV_LEAVE_NOW) {
		ADD(LK_NORMAL, C_VALUE "Nothing is running.");
		ADD(LK_NORMAL, "%s", "");
		ADD(LK_NORMAL, C_VALUE "Press START to leave.");
		if (box) { ADD(LK_NORMAL, "%s", ""); ADD(LK_BKEY, C_VALUE "B:back"); }
		return n;
	}
	tv_leave_counts(t, sizeof(t), xf, sv, box);
	ADD(LK_RUN, C_VALUE "%s", t);
	ADD(LK_O1, "%s", "");
	if (wait) ADD(LK_PARA, C_VALUE "Leaves by itself when done.");
	else {
		ADD(LK_O2, C_DIM "Leaving now:");
		static const char *const paras[2] = { "Transfers: connections are cut, copies are incomplete.", "Save write: may be half written. Restore the backup from .gcremote/backups." };
		for (int p = 0; p < 2; p++) {
			if (!(p == 0 ? xf : sv)) continue;
			int off[8], ln[8], np = wrap_text(paras[p], (int)strlen(paras[p]), tw, tw - 2, off, ln, 8);
			for (int i = 0; i < np; i++) ADD(LK_PARA, C_VALUE "%s%.*s", i ? "  " : "", ln[i], paras[p] + off[i]);
		}
	}
	ADD(LK_O3, "%s", "");
	int cells = tv_leave_cells(st->hold_ms, tw);
	snprintf(t, sizeof(t), "%s%*s" C_KEY "%*s", sv > 0 ? C_ERRBAR : C_WARNBAR, cells, "", tw - cells, "");
	ADD(LK_BAR, "%s", t);
	if (st->hold_ms > 0) ADD(LK_PROMPT, C_VALUE "Keep holding START: %d s", tv_leave_secs(st->hold_ms));
	else if (st->leave_cancelled) ADD(LK_PROMPT, C_WARN "Cancelled");
	else ADD(LK_PROMPT, C_VALUE "%s", wait ? "Hold START 5 s to leave now" : "Hold START for 5 s to leave");
	if (!wait) {
		const char *a = tw >= 35 ? "A:wait for it to finish, then leave" : tw >= 25 ? "A:wait for it, then leave" : "A:wait, then leave";
		ADD(LK_AKEY, C_VALUE "%s", a);
	}
	if (box) ADD(LK_BKEY, C_VALUE "%s", wait ? "B:stop waiting" : "B:back");
#undef ADD
	return n;
}

static void leave_page(const tv_state *st, tv_screen *o, int rows, int w)
{
	int tw = w - 2, wait = st->leave_open == 2;
	lrow r[LMAX];
	int n = leave_rows(st, tw, 0, r), avail = rows - 2;
	static const int drop[3] = { LK_O1, LK_O2, LK_O3 };
	for (int d = 0; d < 3 && n > avail; d++)
		for (int i = 0; i < n; i++) if (r[i].kind == drop[d]) { memmove(&r[i], &r[i + 1], (size_t)(n - i - 1) * sizeof(lrow)); n--; break; }
	while (n > avail) {                                       /* still too long: the paragraph rows from the bottom, then the A row */
		int victim = -1;
		for (int i = n - 1; i >= 0; i--) if (r[i].kind == LK_PARA) { victim = i; break; }
		if (victim < 0) for (int i = n - 1; i >= 0; i--) if (r[i].kind == LK_AKEY) { victim = i; break; }
		if (victim < 0) { for (int i = n - 1; i >= 0; i--) if (r[i].kind == LK_O1 || r[i].kind == LK_O2 || r[i].kind == LK_O3 || r[i].kind == LK_NORMAL) { victim = i; break; } }
		if (victim < 0) break;
		memmove(&r[victim], &r[victim + 1], (size_t)(n - victim - 1) * sizeof(lrow)); n--;
	}
	tv_leave_state state = tv_leave_step(st->hold_ms, st->xfers_active, st->saves_writing);
	const char *right = wait ? "B:stop waiting" : "B:back";
	(void)state;
	top_bar(o, rows, w, st, wait ? "Waiting to leave" : "Leave gcremote?", &right, 1);
	for (int i = 0; i < n; i++) {
		char t[TEXT_BYTES];
		snprintf(t, sizeof(t), " %s%s", r[i].t, r[i].kind == LK_BAR ? C_RESET : "");
		put_raw(o, rows, w, t);
	}
}

/* the 64 column box over the page that is already in `o` */
static void leave_box(const tv_state *st, tv_screen *o, int rows, int w)
{
	int tw = 42, bw = 46, lm = (w - bw) / 2;
	lrow r[LMAX];
	int n = leave_rows(st, tw, 1, r), total = n + 1, top = (rows - total) / 2;
	int xf = st->xfers_active, sv = st->saves_writing;
	int nothing = tv_leave_step(st->hold_ms, xf, sv) == TV_LEAVE_NOW;
	const char *name = st->leave_open == 2 ? "Waiting to leave" : "Leave gcremote?";
	const char *col = nothing ? C_KEY : sv > 0 ? C_ERRBAR : C_WARNBAR;
	while (o->n < top + total && o->n < TV_MAX_ROWS) { o->row[o->n][0] = 0; o->n++; }
	for (int i = 0; i < total; i++) {
		char t[TEXT_BYTES], body[TEXT_BYTES];
		if (top + i >= TV_MAX_ROWS) break;
		if (i == 0) {
			snprintf(body, sizeof(body), "%s %s", col, name);
			pad_to(body, sizeof(body), bw);
			snprintf(t, sizeof(t), "%*s%s" C_RESET, lm, "", body);
		} else {
			snprintf(body, sizeof(body), "%s", r[i - 1].t);
			if (r[i - 1].kind == LK_BAR) { char bar[TEXT_BYTES]; snprintf(bar, sizeof(bar), "%s", body); snprintf(body, sizeof(body), "%s" C_RESET, bar); }
			else pad_to(body, sizeof(body), tw);
			snprintf(t, sizeof(t), "%*s" C_KEY " " C_RESET " %s" C_RESET " " C_KEY " " C_RESET, lm, "", body);
		}
		int save = o->n;
		o->n = top + i;
		put_raw(o, rows, w, t);
		o->n = save;
	}
}

/* ---------- the whole screen ---------- */

void tv_layout(const tv_state *st, tv_screen *o)
{
	int rows = st->rows > TV_MAX_ROWS ? TV_MAX_ROWS : st->rows, w = st->cols > MAXCOLS ? MAXCOLS : st->cols;
	o->n = 0; o->log_rows = 0; o->back = 0; o->status_rows = o->status_total = o->menu_rows = o->menu_total = o->menu_sel0 = 0;
	if (rows < 1 || w < 1) return;
	int kind = tv_screen_kind(st->menu_open, st->leave_open, w, rows);
	if (kind == TV_SCR_MENU) settings_page(st, o, rows, w);
	else if (kind == TV_SCR_LEAVE_PAGE) leave_page(st, o, rows, w);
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

unsigned tv_log_start(const char *log, unsigned len)
{
	if (len >= 2) {
		int lv = (unsigned char)log[0], cl = (unsigned char)log[1];
		if (lv >= TV_LV_INFO && lv <= TV_LV_ERR && (cl == TV_CL_NONE || (cl >= 0x10 && cl < 0x10 + 12))) return 0;      /* a whole entry from the first byte */
	}
	for (unsigned i = 0; i < len; i++) if (log[i] == '\n') return i + 1 <= len ? i + 1 : len;
	return len;
}
