/*
 * vi_impl.h - a small vi for the gcremote shell (included by shell_impl.h).
 * Text files up to 1 MB; CRLF files stay CRLF. Saves go to a temporary file that is
 * then swapped in, so a failed save does not destroy the original.
 */

#define VI_MAX_FILE (1024 * 1024)

typedef struct { char *s; int len, cap; } viline;

typedef struct {
	term *t;
	char path[PATH_MAX_LEN];
	viline *ln;
	int n, cap;
	int cx, cy, top, left;       /* cursor (byte in line, line), first shown line, first shown column */
	int want_col;                /* column to return to when moving up and down */
	int dirty, crlf, final_nl, quit;
	char msg[160];
	char *undo;                  /* whole text before the last change */
	int undo_cx, undo_cy;
	char *yank;                  /* yanked text; whole lines when yank_lines */
	int yank_lines;
	char search[128];
} vi;

static int vi_rows(vi *v) { return v->t->rows - 1; }

static void vi_ensure(viline *l, int need)
{
	if (need + 1 <= l->cap) return;
	int cap = l->cap ? l->cap : 16;
	while (cap < need + 1) cap *= 2;
	char *s = realloc(l->s, cap);
	if (!s) return;
	l->s = s;
	l->cap = cap;
}

static int vi_insert_lines(vi *v, int at, int count)
{
	if (v->n + count > v->cap) {
		int cap = v->cap ? v->cap * 2 : 256;
		while (cap < v->n + count) cap *= 2;
		viline *ln = realloc(v->ln, cap * sizeof(viline));
		if (!ln) return -1;
		v->ln = ln;
		v->cap = cap;
	}
	memmove(v->ln + at + count, v->ln + at, (v->n - at) * sizeof(viline));
	for (int i = 0; i < count; i++) { v->ln[at + i].s = NULL; v->ln[at + i].len = v->ln[at + i].cap = 0; vi_ensure(&v->ln[at + i], 0); v->ln[at + i].s[0] = 0; }
	v->n += count;
	return 0;
}

static void vi_delete_lines(vi *v, int at, int count)
{
	if (at + count > v->n) count = v->n - at;
	for (int i = 0; i < count; i++) free(v->ln[at + i].s);
	memmove(v->ln + at, v->ln + at + count, (v->n - at - count) * sizeof(viline));
	v->n -= count;
	if (v->n == 0) vi_insert_lines(v, 0, 1);
}

static void vi_set_line(viline *l, const char *s, int len)
{
	vi_ensure(l, len);
	memcpy(l->s, s, len);
	l->s[len] = 0;
	l->len = len;
}

/* whole text as one string (for undo) */
static char *vi_join(vi *v, int *outlen)
{
	int total = 0;
	for (int i = 0; i < v->n; i++) total += v->ln[i].len + 1;
	char *buf = malloc(total + 1), *p = buf;
	if (!buf) return NULL;
	for (int i = 0; i < v->n; i++) { memcpy(p, v->ln[i].s, v->ln[i].len); p += v->ln[i].len; *p++ = '\n'; }
	*p = 0;
	if (outlen) *outlen = total;
	return buf;
}

static void vi_load_text(vi *v, const char *text, int len)
{
	while (v->n) { free(v->ln[v->n - 1].s); v->n--; }
	const char *p = text, *end = text + len;
	while (p < end) {
		const char *nl = memchr(p, '\n', end - p);
		int l = nl ? nl - p : end - p;
		if (vi_insert_lines(v, v->n, 1)) break;
		vi_set_line(&v->ln[v->n - 1], p, l);
		p += l + (nl ? 1 : 0);
	}
	if (!v->n) vi_insert_lines(v, 0, 1);
}

static void vi_snapshot(vi *v)
{
	free(v->undo);
	v->undo = vi_join(v, NULL);
	v->undo_cx = v->cx;
	v->undo_cy = v->cy;
}

static void vi_undo(vi *v)
{
	if (!v->undo) { snprintf(v->msg, sizeof(v->msg), "Nothing to undo"); return; }
	char *now = vi_join(v, NULL);
	int ncx = v->cx, ncy = v->cy;
	char *u = v->undo;
	int ulen = strlen(u);
	if (ulen && u[ulen - 1] == '\n') ulen--;                /* vi_join adds one per line */
	vi_load_text(v, u, ulen);
	if (ulen == 0 && v->n > 1) vi_delete_lines(v, 1, v->n - 1);
	free(u);
	v->undo = now;                                          /* u again = redo */
	v->cx = v->undo_cx; v->cy = v->undo_cy;
	v->undo_cx = ncx; v->undo_cy = ncy;
	v->dirty = 1;
}

/* ---------- display columns ---------- */

static int vi_is_cont(unsigned char c) { return (c & 0xC0) == 0x80; }

static int vi_col_of(const viline *l, int byte)
{
	int col = 0;
	for (int i = 0; i < byte && i < l->len; i++) {
		unsigned char c = l->s[i];
		if (c == '\t') col = (col / 8 + 1) * 8;
		else if (!vi_is_cont(c)) col++;
	}
	return col;
}

static int vi_byte_at_col(const viline *l, int col)
{
	int c = 0, i = 0;
	while (i < l->len) {
		int next = c;
		unsigned char ch = l->s[i];
		if (ch == '\t') next = (c / 8 + 1) * 8; else next = c + 1;
		if (next > col) break;
		c = next;
		i++;
		while (i < l->len && vi_is_cont((unsigned char)l->s[i])) i++;
	}
	return i;
}

static void vi_clamp(vi *v, int insert)
{
	if (v->cy >= v->n) v->cy = v->n - 1;
	if (v->cy < 0) v->cy = 0;
	viline *l = &v->ln[v->cy];
	int max = insert ? l->len : (l->len ? l->len - 1 : 0);
	if (v->cx > max) v->cx = max;
	if (v->cx < 0) v->cx = 0;
	while (v->cx > 0 && v->cx < l->len && vi_is_cont((unsigned char)l->s[v->cx])) v->cx--;
}

static void vi_render(vi *v, int insert)
{
	int rows = vi_rows(v), cols = v->t->cols;
	if (v->cy < v->top) v->top = v->cy;
	if (v->cy >= v->top + rows) v->top = v->cy - rows + 1;
	int ccol = vi_col_of(&v->ln[v->cy], v->cx);
	if (ccol < v->left) v->left = ccol;
	if (ccol >= v->left + cols - 1) v->left = ccol - cols + 2;

	int cap = (rows + 2) * (cols * 4 + 16) + 256, n = 0;
	char *out = malloc(cap);
	if (!out) return;
	/* every row is placed with its own cursor position and nothing ends in a line break,
	 * so the screen never scrolls, even when the terminal is shorter than it said */
	n += snprintf(out + n, cap - n, "\x1b[?25l");
	for (int r = 0; r < rows; r++) {
		int li = v->top + r;
		n += snprintf(out + n, cap - n, "\x1b[%d;1H", r + 1);
		if (li >= v->n) { n += snprintf(out + n, cap - n, "\x1b[34;1m~\x1b[37;0m"); }
		else {
			viline *l = &v->ln[li];
			int col = 0;
			for (int i = 0; i < l->len && col < v->left + cols; i++) {
				unsigned char c = l->s[i];
				if (c == '\t') {
					int next = (col / 8 + 1) * 8;
					for (; col < next; col++) if (col >= v->left && col < v->left + cols) out[n++] = ' ';
				} else if (vi_is_cont(c)) {
					if (col - 1 >= v->left && col - 1 < v->left + cols) out[n++] = c;
				} else {
					if (col >= v->left && col < v->left + cols) out[n++] = c < 32 || c == 127 ? '?' : c;
					col++;
				}
				if (n > cap - 64) break;
			}
		}
		n += snprintf(out + n, cap - n, "\x1b[K");
	}
	/* status line */
	char status[300];
	if (v->msg[0]) snprintf(status, sizeof(status), "%s", v->msg);
	else snprintf(status, sizeof(status), "%s%s%s  line %d/%d  col %d%s", insert ? "-- INSERT --  " : "",
	              base_name(v->path), v->dirty ? " [changed]" : "", v->cy + 1, v->n, ccol + 1, v->crlf ? "  CRLF" : "");
	status[cols > 1 ? cols - 1 : 1] = 0;
	n += snprintf(out + n, cap - n, "\x1b[%d;1H\x1b[7m%s\x1b[K\x1b[0m", rows + 1, status);
	n += snprintf(out + n, cap - n, "\x1b[%d;%dH\x1b[?25h", v->cy - v->top + 1, ccol - v->left + 1);
	term_write(v->t, out, n);
	free(out);
}

/* ---------- file ---------- */

static int vi_load(vi *v)
{
	session *s = v->t->s;
	s64 size = v_filesize(v->path);
	if (size < 0) {
		if (v_isdir(v->path)) { term_printf(v->t, "vi: %s is a folder\n", v->path); return -1; }
		vi_insert_lines(v, 0, 1);                     /* new file */
		v->final_nl = 1;
		snprintf(v->msg, sizeof(v->msg), "\"%s\" [new file]", base_name(v->path));
		return 0;
	}
	if (size > VI_MAX_FILE) { { char sz[24]; term_printf(v->t, "vi: %s is too big (%s, limit 1 MiB)\n", v->path, fmt_size(sz, (unsigned long long)size)); } return -1; }
	char *buf = malloc(size + 1);
	if (!buf) { term_puts(v->t, "vi: out of memory\n"); return -1; }
	vfile vf;
	int r = v_open(v->path, &vf, s->fi, 0, 0);
	if (r) { free(buf); term_err(v->t, "vi: %s: %s\n", v->path, errtext(r)); return -1; }
	u32 off = 0;
	while (!r && off < (u32)size) {
		u32 n = (u32)size - off > IO_SIZE ? IO_SIZE : (u32)size - off;
		if (v_read(&vf, s->buf, n, off)) r = 1; else memcpy(buf + off, s->buf, n);
		off += n;
	}
	v_close(&vf);
	if (r) { free(buf); term_printf(v->t, "vi: read error\n"); return -1; }
	if (memchr(buf, 0, size)) { free(buf); term_printf(v->t, "vi: %s looks like a binary file, not opening it\n", v->path); return -1; }
	int crs = 0, nls = 0;
	for (s64 i = 0; i < size; i++) if (buf[i] == '\n') { nls++; if (i && buf[i - 1] == '\r') crs++; }
	v->crlf = nls && crs * 2 > nls;
	v->final_nl = size == 0 || buf[size - 1] == '\n';
	int len = size;
	if (v->final_nl && len) len--;
	vi_load_text(v, buf, len);
	if (v->crlf) for (int i = 0; i < v->n; i++) if (v->ln[i].len && v->ln[i].s[v->ln[i].len - 1] == '\r') v->ln[i].s[--v->ln[i].len] = 0;
	free(buf);
	{ char sz[24]; snprintf(v->msg, sizeof(v->msg), "\"%s\" %d line%s, %s", base_name(v->path), v->n, v->n == 1 ? "" : "s", fmt_size(sz, (unsigned long long)size)); }
	return 0;
}

static int vi_save(vi *v)
{
	session *s = v->t->s;
	char tmp[PATH_MAX_LEN];
	if (snprintf(tmp, sizeof(tmp), "%s.vi-tmp", v->path) >= (int)sizeof(tmp)) { snprintf(v->msg, sizeof(v->msg), "Path too long to save"); return -1; }
	v_delete(tmp);
	vfile vf;
	int r = v_open(tmp, &vf, s->fi, 1, 0);
	if (r) { snprintf(v->msg, sizeof(v->msg), "Cannot write: %s", errtext(r)); return -1; }
	u32 off = 0, fill = 0;
	for (int i = 0; i < v->n && !r; i++) {
		int last = i == v->n - 1;
		const char *eol = last && !v->final_nl ? "" : v->crlf ? "\r\n" : "\n";
		const char *parts[2] = { v->ln[i].s, eol };
		int lens[2] = { v->ln[i].len, (int)strlen(eol) };
		for (int p = 0; p < 2 && !r; p++) {
			const char *src = parts[p];
			int left = lens[p];
			while (left && !r) {
				int take = IO_SIZE - fill < (u32)left ? (int)(IO_SIZE - fill) : left;
				memcpy(s->buf + fill, src, take);
				fill += take; src += take; left -= take;
				if (fill == IO_SIZE) { r = v_write(&vf, s->buf, fill, off); off += fill; fill = 0; }
			}
		}
	}
	if (!r && fill) { r = v_write(&vf, s->buf, fill, off); off += fill; }
	if (v_close(&vf)) r = 1;
	if (r) { v_delete(tmp); snprintf(v->msg, sizeof(v->msg), "Write error, file not changed"); return -1; }
	if (v_exists(v->path)) {
		r = v_delete(v->path);
		if (r) { snprintf(v->msg, sizeof(v->msg), "Cannot replace the file (%s); your text is in %s", errtext(r), base_name(tmp)); return -1; }
	}
	r = do_rename(s, tmp, v->path);
	if (r) { snprintf(v->msg, sizeof(v->msg), "Rename failed (%s); your text is in %s", errtext(r), base_name(tmp)); return -1; }
	v->dirty = 0;
	{ char sz[24]; log_c(s, "vi saved %s (%s)", v->path, fmt_size(sz, off)); }
	{ char sz[24]; snprintf(v->msg, sizeof(v->msg), "\"%s\" %d line%s, %s written", base_name(v->path), v->n, v->n == 1 ? "" : "s", fmt_size(sz, off)); }
	return 0;
}

/* ---------- editing primitives ---------- */

static void vi_insert_char(vi *v, char c)
{
	viline *l = &v->ln[v->cy];
	vi_ensure(l, l->len + 1);
	memmove(l->s + v->cx + 1, l->s + v->cx, l->len - v->cx + 1);
	l->s[v->cx++] = c;
	l->len++;
	v->dirty = 1;
}

static void vi_split_line(vi *v)
{
	if (vi_insert_lines(v, v->cy + 1, 1)) return;
	viline *l = &v->ln[v->cy];
	vi_set_line(&v->ln[v->cy + 1], l->s + v->cx, l->len - v->cx);
	l->len = v->cx;
	l->s[l->len] = 0;
	v->cy++;
	v->cx = 0;
	v->dirty = 1;
}

static void vi_join_next(vi *v, int with_space)
{
	if (v->cy + 1 >= v->n) return;
	viline *a = &v->ln[v->cy], *b = &v->ln[v->cy + 1];
	const char *src = b->s;
	int blen = b->len;
	if (with_space) while (blen && (*src == ' ' || *src == '\t')) { src++; blen--; }
	int sp = with_space && a->len && blen ? 1 : 0;
	vi_ensure(a, a->len + sp + blen);
	v->cx = a->len;
	if (sp) a->s[a->len++] = ' ';
	memcpy(a->s + a->len, src, blen);
	a->len += blen;
	a->s[a->len] = 0;
	vi_delete_lines(v, v->cy + 1, 1);
	v->dirty = 1;
}

static void vi_delete_range(vi *v, int from, int to)       /* bytes [from, to) of the current line */
{
	viline *l = &v->ln[v->cy];
	if (to > l->len) to = l->len;
	if (from >= to) return;
	free(v->yank);
	v->yank = malloc(to - from + 1);
	if (v->yank) { memcpy(v->yank, l->s + from, to - from); v->yank[to - from] = 0; v->yank_lines = 0; }
	memmove(l->s + from, l->s + to, l->len - to + 1);
	l->len -= to - from;
	v->dirty = 1;
}

static int vi_class(int c) { return c == ' ' || c == '\t' ? 0 : (isalnum(c) || c == '_' || c >= 128) ? 1 : 2; }

static void vi_word_forward(vi *v)
{
	viline *l = &v->ln[v->cy];
	int i = v->cx;
	if (i < l->len) {
		int cl = vi_class((unsigned char)l->s[i]);
		while (i < l->len && vi_class((unsigned char)l->s[i]) == cl && cl) i++;
	}
	while (i < l->len && vi_class((unsigned char)l->s[i]) == 0) i++;
	if (i >= l->len && v->cy + 1 < v->n) { v->cy++; v->cx = 0; l = &v->ln[v->cy]; i = 0; while (i < l->len && vi_class((unsigned char)l->s[i]) == 0) i++; }
	v->cx = i;
}

static void vi_word_back(vi *v)
{
	viline *l = &v->ln[v->cy];
	int i = v->cx;
	if (i == 0 && v->cy > 0) { v->cy--; l = &v->ln[v->cy]; i = l->len; }
	while (i > 0 && vi_class((unsigned char)l->s[i - 1]) == 0) i--;
	if (i > 0) { int cl = vi_class((unsigned char)l->s[i - 1]); while (i > 0 && vi_class((unsigned char)l->s[i - 1]) == cl) i--; }
	v->cx = i;
}

static void vi_word_end(vi *v)
{
	viline *l = &v->ln[v->cy];
	int i = v->cx + 1;
	while (i < l->len && vi_class((unsigned char)l->s[i]) == 0) i++;
	if (i < l->len) { int cl = vi_class((unsigned char)l->s[i]); while (i + 1 < l->len && vi_class((unsigned char)l->s[i + 1]) == cl) i++; }
	if (i >= l->len) i = l->len ? l->len - 1 : 0;
	v->cx = i;
}

static int vi_find(vi *v, int dir)
{
	if (!v->search[0]) { snprintf(v->msg, sizeof(v->msg), "No previous search"); return 0; }
	int sl = strlen(v->search);
	for (int k = 1; k <= v->n + 1; k++) {
		int li = ((v->cy + (dir > 0 ? 0 : 0)) + v->n * 2 + dir * (k - 1)) % v->n;
		viline *l = &v->ln[li];
		if (dir > 0) {
			int start = k == 1 ? v->cx + 1 : 0;
			for (int i = start; i + sl <= l->len; i++) if (!memcmp(l->s + i, v->search, sl)) { v->cy = li; v->cx = i; return 1; }
		} else {
			int start = k == 1 ? v->cx - 1 : l->len - sl;
			for (int i = start; i >= 0; i--) if (i + sl <= l->len && !memcmp(l->s + i, v->search, sl)) { v->cy = li; v->cx = i; return 1; }
		}
	}
	snprintf(v->msg, sizeof(v->msg), "Not found: %s", v->search);
	return 0;
}

/* Bottom-line prompt for : and / ; returns 0 when cancelled */
static int vi_prompt(vi *v, char lead, char *out, int max)
{
	int len = 0;
	for (;;) {
		char line[300];
		int n = snprintf(line, sizeof(line), "\x1b[%d;1H%c%.*s\x1b[K", v->t->rows, lead, len, out);
		term_write(v->t, line, n);
		int k = term_key(v->t);
		if (k < 0 || k == 27 || k == 3) return 0;
		if (k == '\r' || k == '\n') { out[len] = 0; return 1; }
		if (k == 127 || k == 8) { if (!len) return 0; len--; continue; }
		if (k >= 32 && k < 256 && len < max - 1) out[len++] = k;
	}
}

static void vi_command(vi *v, char *cmd)
{
	while (*cmd == ' ') cmd++;
	if (isdigit((unsigned char)*cmd)) { v->cy = atoi(cmd) - 1; v->cx = 0; return; }
	if (!strcmp(cmd, "$")) { v->cy = v->n - 1; return; }
	int force = cmd[0] && cmd[strlen(cmd) - 1] == '!';
	if (force) cmd[strlen(cmd) - 1] = 0;
	if (!strcmp(cmd, "w")) vi_save(v);
	else if (!strcmp(cmd, "wq") || !strcmp(cmd, "x")) { if (!v->dirty && !strcmp(cmd, "x")) v->quit = 1; else if (!vi_save(v)) v->quit = 1; }
	else if (!strcmp(cmd, "q")) {
		if (v->dirty && !force) snprintf(v->msg, sizeof(v->msg), "Unsaved changes: :w to save, :q! to quit without saving");
		else v->quit = 1;
	}
	else snprintf(v->msg, sizeof(v->msg), "Unknown command :%s (have :w :q :q! :wq :x :<line>)", cmd);
}

static void vi_yank_lines(vi *v, int n)
{
	int cnt = n < v->n - v->cy ? n : v->n - v->cy, total = 0;
	for (int i = 0; i < cnt; i++) total += v->ln[v->cy + i].len + 1;
	free(v->yank);
	v->yank = malloc(total + 1);
	if (!v->yank) return;
	char *q = v->yank;
	for (int i = 0; i < cnt; i++) { memcpy(q, v->ln[v->cy + i].s, v->ln[v->cy + i].len); q += v->ln[v->cy + i].len; *q++ = '\n'; }
	*q = 0;
	v->yank_lines = 1;
	snprintf(v->msg, sizeof(v->msg), "%d line%s yanked", cnt, cnt > 1 ? "s" : "");
}

/* ---------- main loop ---------- */

static void vi_insert_mode(vi *v)
{
	for (;;) {
		vi_clamp(v, 1);
		vi_render(v, 1);
		v->msg[0] = 0;
		int k = term_key(v->t);
		if (k < 0) { v->quit = 1; return; }
		if (k == 27 || k == 3) { if (v->cx > 0) v->cx--; return; }
		viline *l = &v->ln[v->cy];
		switch (k) {
		case '\r': case '\n': vi_split_line(v); break;
		case 127: case 8:
			if (v->cx > 0) { int p = v->cx - 1; while (p > 0 && vi_is_cont((unsigned char)l->s[p])) p--; vi_delete_range(v, p, v->cx); v->cx = p; }
			else if (v->cy > 0) { v->cy--; vi_join_next(v, 0); }
			break;
		case K_DEL: if (v->cx < l->len) { int e = v->cx + 1; while (e < l->len && vi_is_cont((unsigned char)l->s[e])) e++; vi_delete_range(v, v->cx, e); } else vi_join_next(v, 0); break;
		case K_LEFT: if (v->cx > 0) { v->cx--; vi_clamp(v, 1); } break;
		case K_RIGHT: if (v->cx < l->len) { v->cx++; while (v->cx < l->len && vi_is_cont((unsigned char)l->s[v->cx])) v->cx++; } break;
		case K_UP: if (v->cy > 0) { int col = vi_col_of(l, v->cx); v->cy--; v->cx = vi_byte_at_col(&v->ln[v->cy], col); } break;
		case K_DOWN: if (v->cy + 1 < v->n) { int col = vi_col_of(l, v->cx); v->cy++; v->cx = vi_byte_at_col(&v->ln[v->cy], col); } break;
		case K_HOME: v->cx = 0; break;
		case K_END: v->cx = l->len; break;
		default:
			if ((k >= 32 && k < 256 && k != 127) || k == '\t') vi_insert_char(v, k);
		}
	}
}

static void vi_edit(term *t, const char *path)
{
	vi *v = calloc(1, sizeof(vi));
	if (!v) return;
	v->t = t;
	snprintf(v->path, sizeof(v->path), "%s", path);
	if (vi_load(v)) { free(v); return; }
	term_puts(t, "\x1b[?1049h");                        /* alternate screen, like a real vi */
	int count = 0, pending = 0;
	while (!v->quit && !t->closed && !quitting) {
		vi_clamp(v, 0);
		vi_render(v, 0);
		v->msg[0] = 0;
		int k = term_key(t);
		if (k < 0) break;
		if (k >= '1' && k <= '9' && !pending) { count = count * 10 + k - '0'; continue; }
		if (k == '0' && count && !pending) { count *= 10; continue; }
		int n = count ? count : 1;
		count = 0;
		viline *l = &v->ln[v->cy];

		if (pending) {                                  /* second key of dd, yy, dw, cw, cc, gg, ZZ, r */
			int p = pending;
			pending = 0;
			if (p == 'd' && k == 'd') {
				vi_snapshot(v);
				int cnt = n < v->n - v->cy ? n : v->n - v->cy;
				free(v->yank);
				int total = 0;
				for (int i = 0; i < cnt; i++) total += v->ln[v->cy + i].len + 1;
				v->yank = malloc(total + 1);
				if (v->yank) { char *q = v->yank; for (int i = 0; i < cnt; i++) { memcpy(q, v->ln[v->cy + i].s, v->ln[v->cy + i].len); q += v->ln[v->cy + i].len; *q++ = '\n'; } *q = 0; v->yank_lines = 1; }
				vi_delete_lines(v, v->cy, cnt);
				v->dirty = 1;
			} else if (p == 'y' && k == 'y') vi_yank_lines(v, n); else if ((p == 'd' || p == 'c') && (k == 'w' || k == '$')) {
				vi_snapshot(v);
				int from = v->cx, to = l->len;
				if (k == 'w') { int sy = v->cy; for (int i = 0; i < n; i++) vi_word_forward(v); to = v->cy == sy ? v->cx : l->len; v->cy = sy; if (p == 'c') while (to > from && (l->s[to - 1] == ' ' || l->s[to - 1] == '\t')) to--; }
				vi_delete_range(v, from, to);
				v->cx = from;
				if (p == 'c') vi_insert_mode(v);
			} else if (p == 'c' && k == 'c') {
				vi_snapshot(v);
				vi_delete_range(v, 0, l->len);
				v->cx = 0;
				vi_insert_mode(v);
			} else if (p == 'g' && k == 'g') { v->cy = (n > 1 ? n : 1) - 1; v->cx = 0; }
			else if (p == 'Z' && k == 'Z') { if (!v->dirty) v->quit = 1; else if (!vi_save(v)) v->quit = 1; }
			else if (p == 'Z' && k == 'Q') v->quit = 1;
			else if (p == 'r' && k >= 32 && k < 256 && l->len) { vi_snapshot(v); l->s[v->cx] = k; v->dirty = 1; }
			continue;
		}

		int col;
		switch (k) {
		case 'h': case K_LEFT: case 8: case 127: v->cx -= n; break;
		case 'l': case K_RIGHT: case ' ': for (int i = 0; i < n && v->cx < l->len; i++) { v->cx++; while (v->cx < l->len && vi_is_cont((unsigned char)l->s[v->cx])) v->cx++; } break;
		case 'j': case K_DOWN: case '+': case '\r': col = vi_col_of(l, v->cx); v->cy += n; if (v->cy >= v->n) v->cy = v->n - 1; v->cx = k == '+' || k == '\r' ? 0 : vi_byte_at_col(&v->ln[v->cy], col); break;
		case 'k': case K_UP: case '-': col = vi_col_of(l, v->cx); v->cy -= n; if (v->cy < 0) v->cy = 0; v->cx = k == '-' ? 0 : vi_byte_at_col(&v->ln[v->cy], col); break;
		case '0': case K_HOME: v->cx = 0; break;
		case '^': v->cx = 0; while (v->cx < l->len && (l->s[v->cx] == ' ' || l->s[v->cx] == '\t')) v->cx++; break;
		case '$': case K_END: v->cx = l->len; break;
		case 'w': for (int i = 0; i < n; i++) vi_word_forward(v); break;
		case 'b': for (int i = 0; i < n; i++) vi_word_back(v); break;
		case 'e': for (int i = 0; i < n; i++) vi_word_end(v); break;
		case 'G': v->cy = count || n > 1 ? n - 1 : v->n - 1; v->cx = 0; break;
		case 6: case K_PGDN: v->cy += vi_rows(v) * n; v->top += vi_rows(v) * n; if (v->top > v->n - 1) v->top = v->n - 1; break;
		case 2: case K_PGUP: v->cy -= vi_rows(v) * n; v->top -= vi_rows(v) * n; if (v->top < 0) v->top = 0; break;
		case 4: v->cy += vi_rows(v) / 2; break;
		case 21: v->cy -= vi_rows(v) / 2; break;
		case 'i': vi_snapshot(v); vi_insert_mode(v); break;
		case 'a': vi_snapshot(v); if (l->len) { v->cx++; while (v->cx < l->len && vi_is_cont((unsigned char)l->s[v->cx])) v->cx++; } vi_insert_mode(v); break;
		case 'I': vi_snapshot(v); v->cx = 0; while (v->cx < l->len && (l->s[v->cx] == ' ' || l->s[v->cx] == '\t')) v->cx++; vi_insert_mode(v); break;
		case 'A': vi_snapshot(v); v->cx = l->len; vi_insert_mode(v); break;
		case 'o': vi_snapshot(v); if (!vi_insert_lines(v, v->cy + 1, 1)) { v->cy++; v->cx = 0; v->dirty = 1; vi_insert_mode(v); } break;
		case 'O': vi_snapshot(v); if (!vi_insert_lines(v, v->cy, 1)) { v->cx = 0; v->dirty = 1; vi_insert_mode(v); } break;
		case 'x': case K_DEL: if (l->len) { vi_snapshot(v); int e = v->cx; for (int i = 0; i < n && e < l->len; i++) { e++; while (e < l->len && vi_is_cont((unsigned char)l->s[e])) e++; } vi_delete_range(v, v->cx, e); } break;
		case 'X': if (v->cx) { vi_snapshot(v); int s0 = v->cx - n < 0 ? 0 : v->cx - n; vi_delete_range(v, s0, v->cx); v->cx = s0; } break;
		case 'D': vi_snapshot(v); vi_delete_range(v, v->cx, l->len); break;
		case 'C': vi_snapshot(v); vi_delete_range(v, v->cx, l->len); vi_insert_mode(v); break;
		case 'Y': vi_yank_lines(v, n); break;
		case 'J': vi_snapshot(v); for (int i = 0; i < (n > 1 ? n - 1 : 1); i++) vi_join_next(v, 1); break;
		case '~': if (l->len) { vi_snapshot(v); for (int i = 0; i < n && v->cx < l->len; i++, v->cx++) { char c = l->s[v->cx]; l->s[v->cx] = islower((unsigned char)c) ? toupper((unsigned char)c) : tolower((unsigned char)c); } v->dirty = 1; } break;
		case 'p': case 'P':
			if (!v->yank) { snprintf(v->msg, sizeof(v->msg), "Nothing to put"); break; }
			vi_snapshot(v);
			if (v->yank_lines) {
				int at = k == 'p' ? v->cy + 1 : v->cy;
				for (int r = 0; r < n; r++) {
					const char *p = v->yank;
					while (*p) {
						const char *nl = strchr(p, '\n');
						int len = nl ? nl - p : (int)strlen(p);
						if (vi_insert_lines(v, at, 1)) break;
						vi_set_line(&v->ln[at], p, len);
						at++;
						p += len + (nl ? 1 : 0);
					}
				}
				v->cy = k == 'p' ? v->cy + 1 : v->cy;
				v->cx = 0;
			} else {
				if (k == 'p' && l->len) v->cx++;
				for (int r = 0; r < n; r++) for (const char *p = v->yank; *p; p++) vi_insert_char(v, *p);
				v->cx--;
			}
			v->dirty = 1;
			break;
		case 'u': vi_undo(v); break;
		case 'n': vi_find(v, 1); break;
		case 'N': vi_find(v, -1); break;
		case '/': { char s[128]; if (vi_prompt(v, '/', s, sizeof(s))) { if (s[0]) strcpy(v->search, s); vi_find(v, 1); } break; }
		case ':': { char s[128]; if (vi_prompt(v, ':', s, sizeof(s))) vi_command(v, s); break; }
		case 7: v->msg[0] = 0; break;
		case 12: term_puts(t, "\x1b[2J"); break;
		case 'd': case 'y': case 'c': case 'g': case 'Z': case 'r': pending = k; count = n > 1 ? n : 0; break;
		case 27: break;
		default: snprintf(v->msg, sizeof(v->msg), "Unknown key (:q to quit, :wq to save and quit)"); break;
		}
	}
	term_puts(t, "\x1b[?1049l");
	for (int i = 0; i < v->n; i++) free(v->ln[i].s);
	free(v->ln);
	free(v->undo);
	free(v->yank);
	free(v);
}
