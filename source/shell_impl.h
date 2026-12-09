/*
 * shell_impl.h - the interactive shell of gcremote, used by SSH.
 * Included into main.c after the session code, so the Makefile does not build it alone.
 */
#include "theme.h"

#define HIST_LEN        16
#define LINE_MAX_LEN    512

enum { K_UP = 1000, K_DOWN, K_LEFT, K_RIGHT, K_HOME, K_END, K_DEL, K_PGUP, K_PGDN };

typedef struct {
	vfile vf;
	u8 *buf;
	u32 used, off;
	int error;
} shell_output;

typedef struct term {
	session *s;
	s32 sock;
	int cols, rows;
	int crlf;                    /* write "\r\n" for "\n" (a terminal); 0 for ssh exec without a pty */
	/* transport: read up to n bytes, waiting at most ms (-1: until data); >0 bytes, 0 timeout, <0 closed */
	int (*rawrecv)(struct term *t, u8 *buf, int n, int ms);
	int (*rawsend)(struct term *t, const void *buf, int n);
	void *ssh;                   /* WOLFSSH* for ssh sessions */
	int ssh_odd;                 /* unexpected read results in a row */
	int ssh_peer_closed, ssh_io_error;
	int io_wait;                 /* used by the ssh socket callback */
	int probe_eof;               /* rawrecv: the end of the client's input answers -2, not -1 (shell_client_gone) */
	/* decoded bytes waiting to be read */
	u8 in[512];
	int inlen, inpos;
	int closed;
	int failed;                  /* the last command reported an error (for &&) */
	u32 checked_input;
	char *cap;                   /* output of a command before | goes here instead of the terminal */
	int caplen, capmax;
	shell_output *output;
	const char *pin;             /* and is the input of the command after it */
	int pinlen;
	char hist[HIST_LEN][LINE_MAX_LEN];
	int nhist;
} term;

/* ---------- output ---------- */

static void output_flush(shell_output *o)
{
	if (!o->used || o->error) return;
	if (o->used > UINT32_MAX - o->off || v_write(&o->vf, o->buf, o->used, o->off)) o->error = 1;
	else { o->off += o->used; o->used = 0; }
}

static void term_write(term *t, const void *data, int n)
{
	if (t->closed || n <= 0) return;
	if (t->output) {
		shell_output *o = t->output;
		const u8 *p = data;
		while (n && !o->error) {
			int k = 4096 - o->used;
			if (k > n) k = n;
			memcpy(o->buf + o->used, p, k);
			o->used += k;
			p += k;
			n -= k;
			if (o->used == 4096) output_flush(o);
		}
		return;
	}
	if (t->cap) {
		if (t->caplen + n > t->capmax) n = t->capmax - t->caplen;
		if (n > 0) memcpy(t->cap + t->caplen, data, n), t->caplen += n;
		return;
	}
	if (t->rawsend(t, data, n) < 0) t->closed = 1;
}

static void term_puts(term *t, const char *str)
{
	/* "\n" becomes "\r\n" for the terminal */
	const char *p = str;
	while (*p) {
		const char *nl = strchr(p, '\n');
		int len = nl ? nl - p : (int)strlen(p);
		term_write(t, p, len);
		if (!nl) break;
		if (t->crlf && !t->cap && !t->output) term_write(t, "\r\n", 2);
		else term_write(t, "\n", 1);
		p = nl + 1;
	}
}

static void term_printf(term *t, const char *fmt, ...)
{
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	term_puts(t, buf);
}

/* an error message: printed like term_printf, and remembered so "a && b" stops */
static void term_err(term *t, const char *fmt, ...)
{
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	char *cap = t->cap;
	shell_output *output = t->output;
	t->cap = NULL;
	t->output = NULL;
	term_puts(t, buf);
	t->cap = cap;
	t->output = output;
	t->failed = 1;
}

/* used by reply() when a session belongs to the shell */
static void term_line(term *t, const char *text, int failure)
{
	if (failure) term_err(t, "%s\n", text);
	else { term_puts(t, text); term_puts(t, "\n"); }
}

/* Wait up to ms for input (ms < 0: until input, the connection closes, or the program stops).
 * Returns 1 when decoded input is waiting, 0 on timeout, -1 when closed. */
static int term_poll(term *t, int ms)
{
	u64 start = gettime();
	for (;;) {
		if (t->inpos < t->inlen) return 1;
		if (t->closed || quitting) return -1;
		t->inpos = t->inlen = 0;
		int wait = 1000;
		if (ms >= 0) {
			int left = ms - (int)diff_msec(start, gettime());
			if (left <= 0 && ms) return 0;
			if (left < wait) wait = left;
		}
			int r = t->rawrecv(t, t->in, (int)sizeof(t->in), wait < 0 ? 0 : wait);
		if (r < 0) { t->closed = 1; return -1; }
		if (r == 0) { if (!ms) return 0; continue; }
		t->inlen = r;
		t->inpos = 0;
	}
}

static int term_getc(term *t, int ms)
{
	if (term_poll(t, ms) <= 0) return -1;
	return t->in[t->inpos++];
}

/* Next key: plain bytes, or K_* for arrows and friends. -1 when the connection is gone. */
static int term_key(term *t)
{
	int c = term_getc(t, -1);
	if (c != 27) return c;
	int c1 = term_getc(t, 60);              /* a lone ESC has nothing right behind it */
	if (c1 < 0) return 27;
	if (c1 != '[' && c1 != 'O') return 27;
	int c2 = term_getc(t, 60);
	switch (c2) {
	case 'A': return K_UP;
	case 'B': return K_DOWN;
	case 'C': return K_RIGHT;
	case 'D': return K_LEFT;
	case 'H': return K_HOME;
	case 'F': return K_END;
	}
	if (c2 >= '0' && c2 <= '9') {
		int n = c2 - '0', c3;
		while ((c3 = term_getc(t, 60)) >= '0' && c3 <= '9') n = n * 10 + c3 - '0';
		if (c3 == '~') {
			switch (n) {
			case 1: case 7: return K_HOME;
			case 4: case 8: return K_END;
			case 3: return K_DEL;
			case 5: return K_PGUP;
			case 6: return K_PGDN;
			}
		}
	}
	return 27;
}

/* Ctrl-C pressed while a command prints? Looks without waiting. */
static int term_interrupted(term *t)
{
	if (t->inpos == t->inlen) {
		if (!t->crlf) return t->closed;
		u32 now = now_ms();
		if (now - t->checked_input < 25) return t->closed;
		t->checked_input = now;
		if (term_poll(t, 0) <= 0) return t->closed;
	}
	for (int i = t->inpos; i < t->inlen; i++)
		if (t->in[i] == 3) { t->inpos = t->inlen = 0; return 1; }
	return 0;
}

/* a copy runs on the session's thread (copy_client_gone, main.c): has the SSH channel closed? Ctrl-C on a terminal
 * counts as well. Typed input is kept for afterwards. */
static int shell_client_gone(term *t)
{
	if (t->closed) return 1;
	if (t->crlf) return term_interrupted(t);
	if (t->inpos < t->inlen) return 0;                   /* input not read yet: nothing more is looked at */
	t->probe_eof = 1;                                    /* ssh -c "cp ..." < /dev/null: the end of the input is not the end of the client */
	int r = t->rawrecv(t, t->in, (int)sizeof(t->in), 0);
	t->probe_eof = 0;
	if (r > 0) { t->inpos = 0; t->inlen = r; return 0; }
	if (r == -1) { t->closed = 1; return 1; }
	return 0;
}

/* ---------- small helpers ---------- */

static const char *errtext(int r) { return reason_text(r); }          /* the one table of reasons in main.c */

static const char *base_name(const char *path)
{
	const char *b = strrchr(path, '/');
	return b ? b + 1 : path;
}

static int shell_copy_meter(term *t, const char *path, u64 done, u64 total, int finish)
{
	if (!t->crlf || t->cap || t->output || t->closed) return 0;
	if (finish < 0) { term_puts(t, "\r\x1b[K"); return 0; }
	char copied[24], size[24];
	int width = t->cols > 35 ? t->cols - 34 : 1;
	term_printf(t, "\r\x1b[K%.*s  %s / %s (%llu%%)%s", width, base_name(path), fmt_size(copied, done),
	            fmt_size(size, total), (unsigned long long)(total ? done * 100 / total : 100), finish ? "\n" : "");
	return 1;
}

static int is_card_root(const char *path)
{
	char rest[PATH_MAX_LEN];
	return !strcmp(path, "/") || (split_path(path, rest) >= 0 && !strcmp(rest, "/"));
}

/* Parser passes use the same quoting rules. A backslash is literal inside single quotes. */
static int shell_protected(char **p, char *quote)
{
	char ch = **p;
	if (ch == '\\' && *quote != '\'' && (*p)[1]) { ++*p; return 1; }
	if (*quote) { if (ch == *quote) *quote = 0; return 1; }
	if (ch == '\'' || ch == '"') { *quote = ch; return 1; }
	return 0;
}

static int split_words(char *line, char **argv, int max, u8 *wild)
{
	int n = 0;
	char *in = line, *out = line;
	while (*in && n < max) {
		while (*in == ' ' || *in == '\t') in++;
		if (!*in) break;
		argv[n++] = out;
		char quote = 0;
		while (*in && (quote || (*in != ' ' && *in != '\t'))) {
			if ((*in == '"' || *in == '\'') && (!quote || *in == quote)) {
				quote = quote ? 0 : *in;
				in++;
				continue;
			}
			int escaped = *in == '\\' && quote != '\'' && in[1];
			if (escaped) in++;
			if (wild) wild[out - line] = !quote && !escaped && *in == '*';
			*out++ = *in++;
		}
		if (*in) in++;
		if (wild) wild[out - line] = 0;
		*out++ = 0;
	}
	while (*in == ' ' || *in == '\t') in++;
	return *in ? -1 : n;
}

#include "vi_impl.h"

/* ---------- MD5 and CRC32 (for checking game dumps) ---------- */

typedef struct { u32 a, b, c, d; u64 len; u8 buf[64]; } md5ctx;

static void md5_block(md5ctx *m, const u8 *p)
{
	static const u32 K[64] = {
		0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
		0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
		0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
		0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
		0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
		0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
		0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
		0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391 };
	static const u8 R[64] = { 7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22, 5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
		4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23, 6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21 };
	u32 w[16], a = m->a, b = m->b, c = m->c, d = m->d;
	for (int i = 0; i < 16; i++) w[i] = p[4*i] | p[4*i+1] << 8 | p[4*i+2] << 16 | (u32)p[4*i+3] << 24;
	for (int i = 0; i < 64; i++) {
		u32 f, g;
		if (i < 16) { f = (b & c) | (~b & d); g = i; }
		else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
		else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) & 15; }
		else { f = c ^ (b | ~d); g = (7 * i) & 15; }
		u32 tmp = d; d = c; c = b;
		u32 x = a + f + K[i] + w[g];
		b = b + ((x << R[i]) | (x >> (32 - R[i])));
		a = tmp;
	}
	m->a += a; m->b += b; m->c += c; m->d += d;
}

static void md5_init(md5ctx *m) { m->a = 0x67452301; m->b = 0xefcdab89; m->c = 0x98badcfe; m->d = 0x10325476; m->len = 0; }

static void md5_update(md5ctx *m, const u8 *p, u32 n)
{
	u32 have = m->len & 63;
	m->len += n;
	if (have) {
		u32 take = 64 - have < n ? 64 - have : n;
		memcpy(m->buf + have, p, take);
		p += take; n -= take;
		if (have + take < 64) return;
		md5_block(m, m->buf);
	}
	while (n >= 64) { md5_block(m, p); p += 64; n -= 64; }
	memcpy(m->buf, p, n);
}

static void md5_final(md5ctx *m, u8 out[16])
{
	u64 bits = m->len * 8;
	u8 pad = 0x80, zero = 0, lenle[8];
	md5_update(m, &pad, 1);
	while ((m->len & 63) != 56) md5_update(m, &zero, 1);
	for (int i = 0; i < 8; i++) lenle[i] = bits >> (8 * i);
	md5_update(m, lenle, 8);
	u32 v[4] = { m->a, m->b, m->c, m->d };
	for (int i = 0; i < 16; i++) out[i] = v[i / 4] >> (8 * (i % 4));
}

static u32 crc32_update(u32 crc, const u8 *p, u32 n)
{
	static u32 table[256];
	if (!table[1]) {
		for (u32 i = 0; i < 256; i++) {
			u32 c = i;
			for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >> 1) : c >> 1;
			table[i] = c;
		}
	}
	crc = ~crc;
	while (n--) crc = table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
	return ~crc;
}

/* ---------- commands ---------- */

typedef struct { term *t; session *s; int argc; char **argv; const char *words; const u8 *wild; } cmdctx;

static int resolve(cmdctx *c, const char *arg, char *out)
{
	if (join_path(c->s->cwd, arg, out) < 0) { term_err(c->t, "%s: path too long\n", arg); return -1; }
	return 0;
}

static int cmp_entries(const void *a, const void *b)
{
	const fentry *x = a, *y = b;
	if (x->isdir != y->isdir) return y->isdir - x->isdir;
	return strcasecmp(x->name, y->name);
}

static int filename_match(const char *pat, const u8 *wild, const char *name)
{
	const char *p = pat, *retry = NULL, *star = NULL;
	while (*name) {
		if (*p == '*' && (!wild || wild[p - pat])) { star = ++p; retry = name; }
		else if (*p && tolower((u8)*p) == tolower((u8)*name)) { p++; name++; }
		else if (star) { p = star; name = ++retry; }
		else return 0;
	}
	while (*p == '*' && (!wild || wild[p - pat])) p++;
	return !*p;
}

static const u8 *source_pattern(cmdctx *c, const char *arg)
{
	const char *base = base_name(arg);
	const u8 *wild = c->wild + (base - c->words);
	for (int i = 0; base[i]; i++) if (wild[i]) return wild;
	return NULL;
}

/* Collect only matching entries, with the original on-disk spelling. */
static int shell_glob(cmdctx *c, const char *cmd, const char *arg, char *path, const u8 *wild, dirlist *dl, int all)
{
	char *slash = strrchr(path, '/');
	*slash = 0;
	const char *dir = *path ? path : "/", *pat = slash + 1;
	int r = v_listdir(dir, dl);
	if (r) { term_err(c->t, "%s: %s: %s\n", cmd, dir, r < 0 ? "out of memory" : errtext(r)); return -1; }
	int n = 0;
	for (int i = 0; i < dl->n; i++) {
		fentry *e = &dl->e[i];
		if ((!all && e->name[0] == '.' && pat[0] != '.') || !filename_match(pat, wild, e->name)) continue;
		dl->e[n++] = *e;
	}
	dl->n = n;
	if (!n) { term_err(c->t, "%s: %s: no matches\n", cmd, arg); return -1; }
	qsort(dl->e, n, sizeof(fentry), cmp_entries);
	return 0;
}

static void cmd_ls(cmdctx *c)
{
	int longfmt = 0, human = 0, all = 0, first = 1, nargs = 0;
	const char *args[40];
	char path[PATH_MAX_LEN];
	for (int i = 1; i < c->argc; i++) {
		if (c->argv[i][0] == '-' && c->argv[i][1]) {
			human |= strchr(c->argv[i], 'h') != NULL;
			longfmt |= human || strchr(c->argv[i], 'l') != NULL;
			all |= strchr(c->argv[i], 'a') != NULL;
		}
		else args[nargs++] = c->argv[i];
	}
	if (!nargs) args[nargs++] = NULL;
	for (int i = 0; i < nargs; i++) {
		const char *arg = args[i];
		if (resolve(c, arg ? arg : "", path)) continue;
		const u8 *wild = arg ? source_pattern(c, arg) : NULL;
		if (!wild && !v_isdir(path)) {
			s64 sz = v_filesize(path);
			if (sz < 0) term_err(c->t, "ls: %s: no such file or folder\n", arg ? arg : path);
			else if (human) { char size[24]; term_printf(c->t, "%12s  %s\n", fmt_size(size, sz), arg); }
			else if (longfmt) term_printf(c->t, "%12lld  %s\n", (long long)sz, arg);
			else term_printf(c->t, "%s\n", arg);
			continue;
		}
		dirlist dl = {0};
		if (wild) {
			if (shell_glob(c, "ls", arg, path, wild, &dl, all)) { free(dl.e); continue; }
		} else {
			int r = v_listdir(path, &dl);
			if (r) { term_err(c->t, "ls: %s: %s\n", path, r < 0 ? "out of memory" : errtext(r)); free(dl.e); continue; }
			if (!all) dirlist_drop_hidden(&dl);
			if (dl.n && strcmp(path, "/")) qsort(dl.e, dl.n, sizeof(fentry), cmp_entries);
		}
		if (nargs > 1) term_printf(c->t, "%s%s:\n", first ? "" : "\n", path);
		first = 0;
		if (longfmt) {
			for (int k = 0; k < dl.n && !term_interrupted(c->t); k++) {
				fentry *e = &dl.e[k];
				if (e->isdir) term_printf(c->t, "%04d-%02d-%02d         <dir>  %s/\n", e->year, e->mon, e->day, e->name);
				else if (human) {
					char size[24];
					term_printf(c->t, "%04d-%02d-%02d  %12s  %s\n", e->year, e->mon, e->day, fmt_size(size, e->size), e->name);
				} else term_printf(c->t, "%04d-%02d-%02d  %12llu  %s\n", e->year, e->mon, e->day, (unsigned long long)e->size, e->name);
			}
		} else {
			int w = 1;
			for (int k = 0; k < dl.n; k++) { int l = strlen(dl.e[k].name) + (dl.e[k].isdir ? 1 : 0); if (l > w) w = l; }
			w += 2;
			int per = c->t->cap || c->t->output ? 1 : c->t->cols / w;
			if (per < 1) per = 1;
			for (int k = 0; k < dl.n; k++) {
				char nm[260];
				snprintf(nm, sizeof(nm), "%s%s", dl.e[k].name, dl.e[k].isdir ? "/" : "");
				if (per == 1 || k % per == per - 1 || k == dl.n - 1) term_printf(c->t, "%s\n", nm);
				else term_printf(c->t, "%-*s", w, nm);
			}
		}
		free(dl.e);
	}
}

static void cmd_cd(cmdctx *c)
{
	char path[PATH_MAX_LEN];
	if (resolve(c, c->argc > 1 ? c->argv[1] : "/", path)) return;
	if (!v_isdir(path)) { term_err(c->t, "cd: %s: no such folder\n", c->argc > 1 ? c->argv[1] : "/"); return; }
	strcpy(c->s->cwd, path);
}

/* Prints part of a file. mode 0 = cat (all), 1 = head (first n lines), 2 = tail (last n lines), 3 = hexdump */
static void show_file(cmdctx *c, const char *arg, int mode, u32 nlines, u32 hoff, u32 hlen, u64 *seen)
{
	char path[PATH_MAX_LEN];
	vfile vf;
	if (resolve(c, arg, path)) return;
	int r = v_open(path, &vf, c->s->fi, 0, 0);
	if (r) { term_err(c->t, "%s: %s\n", arg, errtext(r)); return; }
	u64 off = 0, end = vf.size;
	if (mode == 2 && vf.size > 65536) off = vf.size - 65536;              /* tail: look at the last 64 KB */
	if (mode == 3) { off = hoff; end = hlen && hoff + (u64)hlen < vf.size ? hoff + hlen : vf.size; }
	u8 *buf = c->s->buf;
	u32 lines = 0;
	char *tailbuf = NULL;
	u32 tailfill = 0;
	if (mode == 2 && !(tailbuf = malloc(65537))) {
		term_err(c->t, "%s: out of memory\n", arg);
		v_close(&vf);
		return;
	}
	while (off < end) {
		u32 n = end - off > 4096 ? 4096 : (u32)(end - off);
		if (v_read(&vf, buf, n, (u32)off)) { term_err(c->t, "%s: read error\n", arg); break; }
		if (mode == 3) {
			for (u32 i = 0; i < n; i += 16) {
				char line[100];
				int p = snprintf(line, sizeof(line), "%08llx  ", (unsigned long long)(off + i));
				for (u32 k = 0; k < 16; k++) p += k + i < n ? snprintf(line + p, sizeof(line) - p, "%02x ", buf[i + k]) : snprintf(line + p, sizeof(line) - p, "   ");
				p += snprintf(line + p, sizeof(line) - p, " ");
				for (u32 k = 0; k < 16 && k + i < n; k++) line[p++] = buf[i + k] >= 32 && buf[i + k] < 127 ? buf[i + k] : '.';
				line[p] = 0;
				term_printf(c->t, "%s\n", line);
			}
		} else if (mode == 2) {
			if (tailbuf) { memcpy(tailbuf + tailfill, buf, n); tailfill += n; }
		} else {
			u32 upto = n;
			if (mode == 1) {
				for (u32 i = 0; i < n; i++) if (buf[i] == '\n' && ++lines >= nlines) { upto = i + 1; break; }
			}
			for (u32 i = 0; i < upto; ) {                  /* "\n" -> "\r\n" */
				u32 j = i;
				while (j < upto && buf[j] != '\n') j++;
				term_write(c->t, buf + i, j - i);
				if (j < upto) { term_puts(c->t, "\n"); j++; }
				i = j;
			}
			if (mode == 1 && lines >= nlines) break;
		}
		off += n;
		if (term_interrupted(c->t)) { term_puts(c->t, "^C\n"); break; }
	}
	if (mode == 2 && tailbuf) {
		tailbuf[tailfill] = 0;
		char *p = tailbuf + tailfill;
		u32 seen = 0;
		if (p > tailbuf && p[-1] == '\n') p--;
		while (p > tailbuf && seen < nlines) { p--; if (*p == '\n') seen++; }
		if (*p == '\n') p++;
		term_puts(c->t, p);
		if (tailfill && tailbuf[tailfill - 1] != '\n') term_puts(c->t, "\n");
		free(tailbuf);
	}
	v_close(&vf);
	if (seen && !c->t->failed) *seen = end;
}

static void follow_file(cmdctx *c, const char *arg, u32 lines)
{
	char path[PATH_MAX_LEN], rest[PATH_MAX_LEN];
	term *t = c->t;
	if (resolve(c, arg, path)) return;
	int dev = split_path(path, rest);
	if (t->cap || t->output || dev < 0 || (devices[dev].kind != DEV_FAT && devices[dev].kind != DEV_FLIPPY) || v_is_virtual(path)) {
		term_err(t, "%s", "tail -f needs one regular storage file and no output redirection\n");
		return;
	}
	u64 off = UINT64_MAX;
	show_file(c, arg, 2, lines, 0, 0, &off);
	if (off == UINT64_MAX) return;
	while (!t->closed && !quitting) {
		if (term_poll(t, 500) < 0) break;
		if (t->inpos < t->inlen) {
			if (term_interrupted(t)) { term_puts(t, "^C\n"); t->failed = 130; break; }
			t->inpos = t->inlen;
		}
		vfile vf;
		int r = v_open(path, &vf, c->s->fi, 0, 0);
		if (r) { term_err(t, "tail: %s: %s\n", arg, errtext(r)); break; }
		if (vf.size < off) off = 0;
		while (off < vf.size && !t->closed) {
			u32 n = vf.size - off > 4096 ? 4096 : (u32)(vf.size - off);
			if (off > UINT32_MAX || v_read(&vf, c->s->buf, n, (u32)off)) { r = FLIPPY_RESULT_DISK_ERR; break; }
			u8 *p = c->s->buf, *end = p + n;
			while (p < end) {
				u8 *nl = memchr(p, '\n', end - p);
				term_write(t, p, nl ? nl - p : end - p);
				if (!nl) break;
				term_puts(t, "\n");
				p = nl + 1;
			}
			off += n;
			if (term_interrupted(t)) { term_puts(t, "^C\n"); t->failed = 130; break; }
		}
		v_close(&vf);
		if (r) term_err(t, "tail: %s: %s\n", arg, errtext(r));
		if (r || t->failed) break;
	}
}

typedef struct {
	const char *pattern;
	int du, human, summary, maxdepth, type, stopped;
} walk_opts;

static u64 shell_walk(cmdctx *c, walk_opts *o, const char *path, int isdir, u64 size, int depth)
{
	if (term_interrupted(c->t)) { o->stopped = 1; return 0; }
	if (c->t->output && c->t->output->error) { o->stopped = 1; return 0; }
	if (!o->du && (!o->type || o->type == (isdir ? 'd' : 'f')) &&
	    (!o->pattern || filename_match(o->pattern, NULL, base_name(path)))) term_printf(c->t, "%s\n", path);
	if (isdir && depth < o->maxdepth) {
		dirlist dl = {0};
		int r = v_listdir(path, &dl);
		if (r) term_err(c->t, "%s: %s\n", path, r < 0 ? "out of memory" : errtext(r));
		size_t len = strlen(path);
		char child[PATH_MAX_LEN];
		int dev = o->du ? split_path(path, child) : -1;
		int card_view = o->du && ((dev >= 0 && devices[dev].kind == DEV_MEMCARD) || v_is_virtual(path));
		for (int i = 0; !r && !o->stopped && i < dl.n; i++) {
			fentry *e = &dl.e[i];
			if (e->synthetic) continue;  /* the backing image is already in this tree */
			if (card_view && !strcasecmp(e->name, "card.raw")) continue;
			if (snprintf(child, sizeof(child), "%s%s%s", path, len == 1 ? "" : "/", e->name) >= (int)sizeof(child))
				term_err(c->t, "%s: path too long\n", e->name);
			else size += shell_walk(c, o, child, e->isdir, e->isdir ? 0 : e->size, depth + 1);
		}
		free(dl.e);
	} else if (isdir && o->du) term_err(c->t, "%s: maximum depth reached; total may be incomplete\n", path);
	if (o->du && !o->stopped && (depth == 0 || (isdir && !o->summary))) {
		if (o->human) { char buf[24]; term_printf(c->t, "%s\t%s\n", fmt_size(buf, size), path); }
		else term_printf(c->t, "%llu\t%s\n", (unsigned long long)(size / 1024 + !!(size % 1024)), path);
	}
	return size;
}

static void cmd_walk(cmdctx *c, int du)
{
	walk_opts o = { .du = du, .maxdepth = 24 };
	const char *arg = "";
	int have_path = 0;
	for (int i = 1; i < c->argc; i++) {
		const char *a = c->argv[i];
		if (du && a[0] == '-') {
			for (const char *p = a + 1; *p; p++) {
				if (*p == 'h') o.human = 1;
				else if (*p == 's') o.summary = 1;
				else goto usage;
			}
		} else if (!du && !strcmp(a, "-name") && i + 1 < c->argc) o.pattern = c->argv[++i];
		else if (!du && !strcmp(a, "-type") && i + 1 < c->argc) {
			const char *kind = c->argv[++i];
			if (strcmp(kind, "f") && strcmp(kind, "d")) goto usage;
			o.type = kind[0];
		} else if (!du && !strcmp(a, "-maxdepth") && i + 1 < c->argc) {
			char *end;
			const char *n = c->argv[++i];
			long limit = strtol(n, &end, 10);
			if (end == n || *end || limit < 0 || limit > 24) goto usage;
			o.maxdepth = limit;
		} else if (a[0] == '-' || have_path) goto usage;
		else { arg = a; have_path = 1; }
	}
	char path[PATH_MAX_LEN];
	if (resolve(c, arg, path)) return;
	int dir = v_isdir(path);
	s64 size = dir ? 0 : v_filesize(path);
	if (size < 0) { term_err(c->t, "%s: %s: no such file or folder\n", c->argv[0], path); return; }
	shell_walk(c, &o, path, dir, size, 0);
	if (o.stopped && !c->t->closed && !(c->t->output && c->t->output->error)) {
		term_puts(c->t, "^C\n");
		c->t->failed = 130;
	}
	return;
usage:
	term_err(c->t, "%s", du ? "usage: du [-h] [-s] [path]\n" : "usage: find [path] [-name pattern] [-type f|d] [-maxdepth 0..24]\n");
}

static int sum_file(cmdctx *c, int md5, const char *path, const char *arg)
{
		vfile vf;
		int r = v_open(path, &vf, c->s->fi, 0, 0);
		if (r) { term_err(c->t, "%s: %s\n", arg, errtext(r)); return 0; }
		md5ctx m;
		md5_init(&m);
		u32 crc = 0;
		u64 off = 0, t0 = gettime(), shown = 0;
		int stop = 0;
		while (off < vf.size && !stop) {
			u32 n = vf.size - off > IO_SIZE ? IO_SIZE : (u32)(vf.size - off);
			if (v_read(&vf, c->s->buf, n, (u32)off)) { term_err(c->t, "%s: read error\n", arg); stop = 2; break; }
			if (md5) md5_update(&m, c->s->buf, n); else crc = crc32_update(crc, c->s->buf, n);
			off += n;
			if (c->t->crlf && !c->t->cap && !c->t->output && vf.size > 8 * 1024 * 1024 && diff_msec(shown, gettime()) > 2000) {
				shown = gettime();
				term_printf(c->t, "\r%s: %llu%%", arg, (unsigned long long)(off * 100 / vf.size));
			}
			if (term_interrupted(c->t)) stop = 1;
		}
		v_close(&vf);
		if (shown) term_puts(c->t, "\r\x1b[K");
		if (stop == 1) { term_err(c->t, "^C\n"); return 1; }
		if (stop) return 0;
		if (md5) {
			u8 d[16];
			md5_final(&m, d);
			char hex[33];
			for (int k = 0; k < 16; k++) sprintf(hex + 2 * k, "%02x", d[k]);
			term_printf(c->t, "%s  %s\n", hex, arg);
		} else term_printf(c->t, "%08x  %s\n", crc, arg);
		u32 ms = diff_msec(t0, gettime());
		if (shown && ms) { char a[24], b[24]; term_printf(c->t, "  (%s in %s)\n", fmt_size(a, vf.size), fmt_time(b, ms)); }
		return 0;
}

static void cmd_sum(cmdctx *c, int md5)
{
	for (int i = 1; i < c->argc; i++) {
		char path[PATH_MAX_LEN];
		const char *arg = c->argv[i];
		if (resolve(c, arg, path)) continue;
		const u8 *wild = source_pattern(c, arg);
		if (!wild) { if (sum_file(c, md5, path, arg)) return; continue; }
		dirlist dl = {0};
		int r = shell_glob(c, md5 ? "md5sum" : "crc32", arg, path, wild, &dl, 0), stop = 0;
		for (int k = 0; !r && !stop && k < dl.n; k++) {
			char file[PATH_MAX_LEN];
			if (snprintf(file, sizeof(file), "%s/%s", path, dl.e[k].name) >= (int)sizeof(file))
				term_err(c->t, "%s: path too long\n", dl.e[k].name);
			else stop = sum_file(c, md5, file, file);
		}
		free(dl.e);
		if (stop) return;
	}
}

/* "X.raw.contents" listed next to "X.raw": the folder a virtual memory card shows (VMC_SUFFIX) */
static int vmc_sibling(const dirlist *dl, int k)
{
	const char *name = dl->e[k].name;
	size_t n = strlen(name), sl = strlen(VMC_SUFFIX);
	if (n <= sl + 4 || strcasecmp(name + n - sl, VMC_SUFFIX) || strncasecmp(name + n - sl - 4, ".raw", 4)) return 0;
	for (int j = 0; j < dl->n; j++)
		if (j != k && !dl->e[j].isdir && strlen(dl->e[j].name) == n - sl && !strncasecmp(dl->e[j].name, name, n - sl)) return 1;
	return 0;
}

/* rm -r */
static int remove_tree(cmdctx *c, const char *path, int depth)
{
	if (depth > 16) return FLIPPY_RESULT_DENIED;
	if (!v_isdir(path)) return v_delete(path);
	dirlist dl = {0};
	int r = v_listdir(path, &dl);
	if (r < 0) r = FLIPPY_RESULT_NOT_ENOUGH_CORE;
	for (int i = 0; !r && i < dl.n; i++) {
		char child[PATH_MAX_LEN];
		if (snprintf(child, sizeof(child), "%s/%s", path, dl.e[i].name) >= (int)sizeof(child)) r = FLIPPY_RESULT_INVALID_NAME;
		else if (dl.e[i].isdir && vmc_sibling(&dl, i)) continue;   /* a virtual card's folder: not real, it goes with its .raw */
		else r = remove_tree(c, child, depth + 1);
	}
	free(dl.e);
	return r ? r : v_delete(path);
}

static void cmd_rm(cmdctx *c, int dirs_only)
{
	int recursive = 0, n = 0;
	for (int i = 1; i < c->argc; i++) if (c->argv[i][0] == '-' && strchr(c->argv[i], 'r')) recursive = 1;
	for (int i = 1; i < c->argc; i++) {
		if (c->argv[i][0] == '-' && c->argv[i][1]) continue;
		char path[PATH_MAX_LEN];
		if (resolve(c, c->argv[i], path)) continue;
		n++;
		if (is_card_root(path)) { term_err(c->t, "%s: a device itself cannot be removed\n", c->argv[i]); continue; }
		int isdir = v_isdir(path);
		if (!isdir && !v_exists(path)) { term_err(c->t, "%s: no such file or folder\n", c->argv[i]); continue; }
		if (dirs_only && !isdir) { term_err(c->t, "%s: not a folder\n", c->argv[i]); continue; }
		if (!dirs_only && isdir && !recursive) { term_err(c->t, "%s: is a folder (use rm -r or rmdir)\n", c->argv[i]); continue; }
		int r = recursive ? remove_tree(c, path, 0) : v_delete(path);
		log_c_done(c->s, LV_DELETE, path, NULL, r);
		if (r) term_err(c->t, "%s: %s\n", c->argv[i], r == FLIPPY_RESULT_DENIED && isdir ? "folder is not empty" : errtext(r));
	}
	if (!n) term_puts(c->t, dirs_only ? "usage: rmdir <folder>...\n" : "usage: rm [-r] <file or folder>...\n");
}

static void cmd_mkdir(cmdctx *c)
{
	int parents = 0, n = 0;
	for (int i = 1; i < c->argc; i++) if (!strcmp(c->argv[i], "-p")) parents = 1;
	for (int i = 1; i < c->argc; i++) {
		if (!strcmp(c->argv[i], "-p")) continue;
		char path[PATH_MAX_LEN];
		if (resolve(c, c->argv[i], path)) continue;
		n++;
		if (parents) {
			int pr = 0;
			char whole[PATH_MAX_LEN];
			snprintf(whole, sizeof(whole), "%s", path);
			for (char *p = strchr(path + 1, '/'); ; p = strchr(p + 1, '/')) {
				if (p) *p = 0;
				if (!v_isdir(path)) {
					int r = v_mkdir(path);
					if (r && !v_isdir(path)) { term_err(c->t, "mkdir: %s: %s\n", path, errtext(r)); pr = r; break; }
				}
				if (!p) break;
				*p = '/';
			}
			log_c_done(c->s, LV_MKDIR, whole, NULL, pr);
		} else {
			int r = v_mkdir(path);
			if (r) term_err(c->t, "mkdir: %s: %s\n", c->argv[i], errtext(r));
			log_c_done(c->s, LV_MKDIR, path, NULL, r);
		}
	}
	if (!n) term_err(c->t, "%s", "usage: mkdir [-p] <folder>...\n");
}

static void cpmv_one(cmdctx *c, int move, const char *src, const char *arg, const char *dst, int dst_dir)
{
	const char *name = move ? "mv" : "cp";
	char to[PATH_MAX_LEN];
	if (!dst_dir) strcpy(to, dst);
	else if (snprintf(to, sizeof(to), "%s%s%s", dst, strcmp(dst, "/") ? "/" : "", base_name(src)) >= (int)sizeof(to)) {
		term_err(c->t, "%s: path too long\n", name);
		return;
	}
	if (is_card_root(src)) { term_err(c->t, "%s: %s is a whole device\n", name, arg); return; }
	u64 t0 = gettime();
	int r = move ? do_rename(c->s, src, to) : do_copy(c->s, src, to);
	log_c_done(c->s, move ? LV_MOVE : LV_COPY, src, to, r);
	if (r) term_err(c->t, "%s: %s -> %s: %s\n", name, arg, to, errtext(r));
	else if (diff_msec(t0, gettime()) > 3000) { char tm[24]; term_printf(c->t, "%s: %s done in %s\n", name, base_name(src), fmt_time(tm, diff_msec(t0, gettime()))); }
}

static void copy_pattern(cmdctx *c, char *src, const char *arg, const u8 *wild, const char *dst)
{
	dirlist dl = {0};
	int r = shell_glob(c, "cp", arg, src, wild, &dl, 0);
	for (int i = 0; !r && i < dl.n; i++) {
		const char *name = dl.e[i].name;
		char file[PATH_MAX_LEN];
		if (snprintf(file, sizeof(file), "%s/%s", src, name) >= (int)sizeof(file)) {
			term_err(c->t, "cp: %s: path too long\n", name);
			continue;
		}
		cpmv_one(c, 0, file, file, dst, 1);
	}
	free(dl.e);
}

/* cp / mv: "cp a b", "cp a b c folder/" */
static void cmd_cpmv(cmdctx *c, int move)
{
	const char *name = move ? "mv" : "cp";
	char *args[32];
	int n = 0;
	for (int i = 1; i < c->argc && n < 32; i++) if (!(c->argv[i][0] == '-' && c->argv[i][1])) args[n++] = c->argv[i];
	if (n < 2) { term_err(c->t, "usage: %s <from>... <to>\n", name); return; }
	char dst[PATH_MAX_LEN];
	if (resolve(c, args[n - 1], dst)) return;
	int dst_dir = v_isdir(dst);
	if (n > 2 && !dst_dir) { term_err(c->t, "%s: %s is not a folder\n", name, args[n - 1]); return; }
	for (int i = 0; i < n - 1; i++) {
		char src[PATH_MAX_LEN];
		if (resolve(c, args[i], src)) continue;
		const u8 *wild = !move ? source_pattern(c, args[i]) : NULL;
		if (wild) {
			if (!dst_dir) term_err(c->t, "cp: %s is not a folder (required for wildcards)\n", args[n - 1]);
			else copy_pattern(c, src, args[i], wild, dst);
		} else cpmv_one(c, move, src, args[i], dst, dst_dir);
	}
}

static void cmd_touch(cmdctx *c)
{
	for (int i = 1; i < c->argc; i++) {
		char path[PATH_MAX_LEN];
		vfile vf;
		if (resolve(c, c->argv[i], path)) continue;
		if (v_exists(path)) continue;                  /* never truncate an existing file */
		int r = v_open(path, &vf, c->s->fi, 1, 0);
		if (r) { term_err(c->t, "touch: %s: %s\n", c->argv[i], errtext(r)); continue; }
		v_close(&vf);
	}
}

static void cmd_df(cmdctx *c)
{
	term_printf(c->t, "%-11s %12s %12s %12s\n", "Device", "Total", "Used", "Free");
	int transfers = xfers_active();
	for (int k = 0; k < NDEV; k++) {
		int i = dev_order[k];
		if (!devices[i].mounted) continue;
		char total[24], used[24], free[24];
		const char *note = "";
		snprintf(total, sizeof(total), "-"); snprintf(used, sizeof(used), "-"); snprintf(free, sizeof(free), "-");
		if (devices[i].kind == DEV_FLIPPY) note = "size not reported";
		else if (devices[i].kind == DEV_DVD) {
			if (dvd_media == DVD_MEDIA_PRESENT) fmt_size(total, dvd_size);
			note = dvd_media == DVD_MEDIA_EMPTY ? "no disc" : "read only";
		} else if (devices[i].kind == DEV_GBA) {
			gba_info_t cart;
			gba_snapshot(&cart);
			if (cart.cart) {
				fmt_size(total, cart.romsize);
				note = "cartridge ROM";
			} else note = "no readable cartridge";
		} else if (transfers || dev_handles[i] || ST_TRYLOCK() != 0) note = "busy";
		else {
			if (!devices[i].mounted || dev_handles[i]) note = "busy";
			else if (devices[i].kind == DEV_MEMCARD) {
				u32 blocks, avail;
				if (mc_space(i, &blocks, &avail)) note = "size unavailable";
				else {
					snprintf(total, sizeof(total), "%u block%s", blocks, blocks == 1 ? "" : "s");
					snprintf(used, sizeof(used), "%u block%s", blocks - avail, blocks - avail == 1 ? "" : "s");
					snprintf(free, sizeof(free), "%u block%s", avail, avail == 1 ? "" : "s");
				}
			} else {
				u64 bytes, avail;
				if (fat_space(i, &bytes, &avail)) note = "size unavailable";
				else {
					fmt_size(total, bytes);
					fmt_size(used, bytes > avail ? bytes - avail : 0);
					fmt_size(free, avail);
				}
			}
			ST_UNLOCK();
		}
		term_printf(c->t, "%-11s %12s %12s %12s%s%s\n", devices[i].folder, total, used, free, *note ? "  " : "", note);
	}
}

typedef struct { const char *name, *usage, *what, *more; } helpentry;

static const helpentry helptab[] = {
	{ "ls",      "ls [-lah] [path...]",         "list a folder",                 "-l shows date and bytes. -h shows readable sizes. Unquoted * matches filenames. Folders end in /. Also: ll, dir." },
	{ "cd",      "cd [path]",                   "change folder",                 "Without a path: back to /. .. goes up one folder." },
	{ "pwd",     "pwd",                         "show the current folder",       NULL },
	{ "echo",    "echo text",                   "print text",                    NULL },
	{ "mkdir",   "mkdir [-p] folder...",        "make a folder",                 "-p also makes missing folders on the way." },
	{ "touch",   "touch file...",               "make an empty file",            "Leaves existing files alone." },
	{ "cp",      "cp from... to",               "copy files or folders",         "Works between devices. Never overwrites: remove the target first. If 'to' is a folder, copies into it. Use * in the source filename to copy matches to an existing folder. Brackets are literal." },
	{ "mv",      "mv from... to",               "move or rename",                "Works between devices (copies, then deletes). Never overwrites." },
	{ "rm",      "rm [-r] path...",             "delete files",                  "-r deletes a folder with everything in it. A device itself cannot be deleted." },
	{ "rmdir",   "rmdir folder...",             "delete an empty folder",        NULL },
	{ "cat",     "cat file...",                 "print a text file",             "Ctrl-C stops it." },
	{ "head",    "head [-n N] file",            "first lines of a file",         "N lines, 10 if not given. Also after a |." },
	{ "grep",    "grep [-i -v -c -n] text [file...]", "lines that contain text",    "-i any case, -v lines without it, -c count, -n line numbers. Also after a |: ls | grep iso" },
	{ "wc",      "wc [file...]",                "count lines, words, bytes",     "Also after a |: ls | wc" },
	{ "sort",    "sort [-r] [file...]",         "sort lines",                    "-r reverse. Also after a |." },
	{ "tail",    "tail [-f] [-n N] file",       "last lines of a file",          "N lines, 10 if not given. -f follows a growing storage file until Ctrl-C. Without -f, also after a |." },
	{ "hexdump", "hexdump [-s off] [-n len] file", "show bytes in hex",          "From offset off, len bytes (256 if not given). Also: xxd." },
	{ "vi",      "vi file",                     "edit a text file",              "i insert, Esc stop inserting, :w save, :q quit, :wq both, :q! quit without saving. "
	                                                                             "Also h j k l, w b, 0 $, gg G, x dd yy p u, /search n. Files up to 1 MiB." },
	{ "md5sum",  "md5sum file...",              "MD5 checksum",                  "For checking game images against redump.org. Ctrl-C stops it." },
	{ "crc32",   "crc32 file...",               "CRC32 checksum",                "For checking game images against redump.org." },
	{ "df",      "df [-h]",                     "free space per device",        "Readable sizes are the default. The FlippyDrive cannot report its size." },
	{ "find",    "find [path] [filters]",       "find files and folders",       "-name pattern (e.g. '*.sav'), -type f or d, -maxdepth N (0 to 24). The default path is the current folder." },
	{ "du",      "du [-hs] [path]",             "total sizes of files",         "Totals in KiB, or readable sizes with -h. -s shows only the total. Does not count disk allocation or synthetic image aliases." },
	{ "devices", "devices",                     "show the devices and their state", "Shows size, partitions and file system where available." },
	{ "rescan",  "rescan",                      "look for new devices",          "Devices put in after the start show up after this (or within a few seconds)." },
	{ "format",  "format device device [exfat]", "format an SD card (FAT32 or exFAT)", "Erases the whole SD card! Type the device twice: format " DEVN_SDCARD_B " " DEVN_SDCARD_B ". Devices: " DEVN_FORMAT_LIST ". "
	                                                                             "FAT32 by default, which every GameCube program reads; add exfat for exFAT (Swiss and other libogc2 programs). "
	                                                                             "The FlippyDrive and the SD card gcremote was started from are refused." },
	{ "info",    "info",                        "version, address and data folder", "Also: status." },
	{ "wget",    "wget [-q] [-O file] url",     "download from the internet",    "http and https (certificates checked; more authorities in .gcremote/cacert.pem). Saves in the current folder." },
	{ "zip",     "zip [-r] archive.zip file...", "make a zip file",               "-r includes folders with everything in them. Compressed (deflate); every unzip tool reads it." },
	{ "unzip",   "unzip file.zip [-d folder]",  "unpack a zip file",             "Into the current folder, or the -d folder. Names that would leave the folder are skipped." },
	{ "backup",  "backup [now]",                "backups on a PC or NAS",        "Every save backup is also copied to the share in config.ini ([backup] target, user, password). "
	                                                                             "Copies that fail are tried again every 10 minutes; backup now tries straight away." },
	{ "update",  "update [install [-f] [force]]", "update gcremote from GitHub",   "update shows the newest release; update install downloads it, checks its checksum, starts it, and "
	                                                                             "replaces the old file once the new one has run for a minute. The old file stays until then. The restart cuts running transfers, so it is refused while one runs (or a save is written): add force to do it anyway." },
	{ "bench",   "bench file [MiB]",            "read speed of a device",        "Reads the file (or only its first MiB mebibytes) from its device only, no network, and shows the speed." },
	{ "screenshot", "screenshot [small | tiny]", "save the TV picture as a PNG", "640x480, in screenshots/ on the device gcremote was started from. small: the same in at most 16 colours, a few KiB (name ends in -small.png); tiny: also halved to 320x240 (-tiny.png)." },
	{ "pad",     "pad key[:ms] ...",            "press controller keys by remote", "Only when [security] remote_pad = on in config.ini. Keys: A B X Y Z START UP DOWN LEFT RIGHT L R, e.g. pad UP UP A or pad START:5000; 150 ms a press and 150 ms between keys, at most 10 s a key and 20 keys. Works like controller 1 (OR-ed with the real pad)." },
	{ "gbp",     "gbp",                         "Game Boy Player status",        "Checks whether the Player is attached and shows current Game Boy read progress without changing modes." },
	{ "log",     "log [lines]",                 "recent activity",               "The same entries and times as the full TV log." },
	{ "date",    "date [sync | set YYYY-MM-DD HH:MM | zone [+1 [eu|none]]]", "show or set the clock",
	                                                                             "The clock is set from the internet when gcremote starts. date sync asks again, date set sets it by hand. "
	                                                                             "date zone shows or sets the timezone: hours (or minutes) from UTC, and eu for EU summer time. By default it is looked up online ([clock] timezone = auto). "
	                                                                             "It is saved in the GameCube's own clock too, so Swiss shows it." },
	{ "hostname","hostname [name]",             "show or set the console's name", "Windows finds the console by this name: \\\\gamecube, ping gamecube, ssh gamecube@gamecube. Letters, digits and -, 15 at most." },
	{ "uptime",  "uptime",                      "time since gcremote started",   NULL },
	{ "run",     "run file.dol [force]",        "start a program",               "Stops gcremote and starts the .dol file. Refused while a transfer or a save write is running; add force to do it anyway." },
	{ "reboot",  "reboot [force]",              "reset the console",             "Refused while a transfer or a save write is running; add force to do it anyway." },
	{ "stop",    "stop [force]",                        "quit gcremote, back to the loader", "Same as START on the controller. gcremote stops answering. Refused while a transfer or a save write is running; add force to do it anyway." },
	{ "passwd",  "passwd",                      "set or remove the password",    "One password for FTP, SSH, SFTP and SMB. Enter twice. Empty (just Enter twice) removes it." },
	{ "config",  "config [section.key [value]]", "show or change a setting",     "Without arguments: the whole config.ini. With section.key: one setting. With a value: saves it; "
	                                                                             "restart to use it. Example: config smb.enabled off. Also Setup on the TV (Y)." },
	{ "restart", "restart [force]",             "start gcremote again",          "Needed after changing settings. Refused while a transfer or a save write is running; add force to do it anyway." },
	{ "clear",   "clear",                       "clear the screen",              NULL },
	{ "help",    "help [command]",              "this list, or help for one",    "Also: command --help." },
	{ "man",     "man command",                 "manual page of a command",      "Opens the full manual page. Space or f: next page, b: back, arrows or j k: one line, g G: start, end, /text: search, n: next match, q: quit." },
	{ "exit",    "exit",                        "close this session only",       "gcremote keeps running. Also Ctrl-D on an empty line. To quit gcremote itself: stop." },
};
#define NHELP ((int)(sizeof(helptab) / sizeof(helptab[0])))

static const char *command_name(const char *n)
{
	static const char *pairs[][2] = { {"ll","ls"},{"dir","ls"},{"md","mkdir"},{LV_COPY,"cp"},{LV_MOVE,"mv"},{"ren","mv"},{LV_RENAME,"mv"},
		{"del","rm"},{LV_DELETE,"rm"},{"xxd","hexdump"},{"md5","md5sum"},{"vim","vi"},{"edit","vi"},{"cls","clear"},
		{"logout","exit"},{"quit","exit"},{"?","help"},{"status","info"} };
	for (unsigned i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) if (!strcmp(n, pairs[i][0])) return pairs[i][1];
	return n;
}

static int help_one(term *t, const char *name)
{
	name = command_name(name);
	for (int i = 0; i < NHELP; i++) {
		if (strcmp(helptab[i].name, name)) continue;
		term_printf(t, "%s\n  %s\n", helptab[i].usage, helptab[i].what);
		if (helptab[i].more) term_printf(t, "  %s\n", helptab[i].more);
		return 1;
	}
	return 0;
}


/* ---------- man: manual pages in a pager, like on Linux ---------- */

typedef struct { const char *name, *options, *examples, *seealso; } manextra;

static const manextra mantab[] = {
	{ "ls", "-l\tlong format: date, size (or <dir>) and name.\n-a\talso show hidden names (those starting with a dot, like .gcremote).", "ls\nls -l /" DEVN_SDCARD_B "/My\\ Games\nll /" DEVN_FLIPPY "/Games", "cd, df" },
	{ "cd", NULL, "cd /" DEVN_SDCARD_B "\ncd ..\ncd \"My Games\"", "pwd, ls" },
	{ "mkdir", "-p\tmake parent folders as needed; no error if the folder exists.", "mkdir -p /" DEVN_SDCARD_B "/saves/gba", "rmdir, rm" },
	{ "cp", NULL, "cp game.iso /" DEVN_SDCARD_B "/\ncp -r /" DEVN_FLIPPY "/Apps /" DEVN_SDCARD_B "/Apps-copy\ncp /" DEVN_DISC "/*.iso /" DEVN_SDCARD_SP2 "/", "mv, rm" },
	{ "mv", NULL, "mv old.txt new.txt\nmv /" DEVN_SDCARD_B "/game.iso /" DEVN_FLIPPY "/Games/", "cp, rm" },
	{ "rm", "-r\tremove folders and everything in them.\n-f\taccepted and ignored.", "rm old.sav\nrm -r /" DEVN_SDCARD_B "/test", "rmdir, mv" },
	{ "head", "-n N\tshow N lines (default 10). -N works too.", "head -n 20 swiss.ini", "tail, cat" },
	{ "tail", "-n N\tshow N lines (default 10). -N works too.", "tail -n 5 log.txt", "head, cat" },
	{ "hexdump", "-s off\tstart at byte off (decimal, or 0x... for hex).\n-n len\tshow len bytes (default 256).", "hexdump game.iso\nhexdump -s 0x20 -n 64 game.iso", "md5sum" },
	{ "vi", NULL, "vi /" DEVN_SDCARD_B "/swiss.ini", "cat" },
	{ "md5sum", NULL, "md5sum /" DEVN_FLIPPY "/Games/*.iso\nmd5sum game.iso", "crc32" },
	{ "crc32", NULL, "crc32 game.iso", "md5sum" },
	{ "format", NULL, "format " DEVN_SDCARD_B " " DEVN_SDCARD_B "\nformat " DEVN_SDCARD_SP2 " " DEVN_SDCARD_SP2 " exfat", "df, devices" },
	{ "log", NULL, "log\nlog 100", "info" },
	{ "run", NULL, "run /" DEVN_FLIPPY "/Apps/gcremote.dol", "reboot, stop" },
	{ "man", NULL, "man ls\nman vi", "help" },
	{ "help", NULL, "help\nhelp cp\ncp --help", "man" },
};

static const manextra *man_extra(const char *name)
{
	for (unsigned i = 0; i < sizeof(mantab) / sizeof(mantab[0]); i++) if (!strcmp(mantab[i].name, name)) return &mantab[i];
	return NULL;
}

typedef struct { char **l; int n, cap; } lines_t;

static void lines_add(lines_t *L, const char *text)
{
	if (L->n == L->cap) {
		int cap = L->cap ? L->cap * 2 : 64;
		char **nl = realloc(L->l, cap * sizeof(char *));
		if (!nl) return;
		L->l = nl;
		L->cap = cap;
	}
	L->l[L->n++] = strdup(text);
}

/* adds text wrapped to width, every line starting with indent spaces */
static void lines_wrap(lines_t *L, const char *text, int indent, int width)
{
	char line[512];
	if (width < indent + 20) width = indent + 20;
	while (*text) {
		const char *nl = strchr(text, '\n');
		int seglen = nl ? nl - text : (int)strlen(text);
		const char *p = text, *end = text + seglen;
		do {
			int room = width - indent, take = end - p;
			if (take > room) {
				take = room;
				while (take > 0 && p[take] != ' ') take--;
				if (take == 0) take = room;
			}
			snprintf(line, sizeof(line), "%*s%.*s", indent, "", take, p);
			lines_add(L, line);
			p += take;
			while (p < end && *p == ' ') p++;
		} while (p < end);
		text = nl ? nl + 1 : text + seglen;
		if (!nl) break;
	}
}

static void man_build(lines_t *L, const helpentry *h, int width)
{
	char up[32], hdr[200];
	int i;
	for (i = 0; h->name[i] && i < 30; i++) up[i] = toupper((unsigned char)h->name[i]);
	up[i] = 0;
	int gap = width - 2 * (strlen(up) + 3) - 15;
	snprintf(hdr, sizeof(hdr), "%s(1)%*s%s%*s%s(1)", up, gap / 2 > 1 ? gap / 2 : 1, "", "gcremote manual", gap - gap / 2 > 1 ? gap - gap / 2 : 1, "", up);
	lines_add(L, hdr);
	lines_add(L, "");
	lines_add(L, "NAME");
	char t[300];
	snprintf(t, sizeof(t), "%s - %s", h->name, h->what);
	lines_wrap(L, t, 7, width);
	lines_add(L, "");
	lines_add(L, "SYNOPSIS");
	lines_wrap(L, h->usage, 7, width);
	lines_add(L, "");
	lines_add(L, "DESCRIPTION");
	lines_wrap(L, h->more ? h->more : h->what, 7, width);
	const manextra *x = man_extra(h->name);
	if (x && x->options) {
		lines_add(L, "");
		lines_add(L, "OPTIONS");
		const char *o = x->options;
		while (*o) {
			const char *nl = strchr(o, '\n');
			char opt[300];
			snprintf(opt, sizeof(opt), "%.*s", nl ? (int)(nl - o) : (int)strlen(o), o);
			char *tab = strchr(opt, '\t');
			if (tab) { *tab = 0; lines_wrap(L, opt, 7, width); lines_wrap(L, tab + 1, 14, width); }
			else lines_wrap(L, opt, 7, width);
			if (!nl) break;
			o = nl + 1;
		}
	}
	if (x && x->examples) { lines_add(L, ""); lines_add(L, "EXAMPLES"); lines_wrap(L, x->examples, 7, width); }
	if (x && x->seealso) { lines_add(L, ""); lines_add(L, "SEE ALSO"); lines_wrap(L, x->seealso, 7, width); }
	lines_add(L, "");
	snprintf(hdr, sizeof(hdr), "gcremote %s%*s%s(1)", BUILD, width - (int)strlen(BUILD) - 9 - (int)strlen(up) - 3 > 1 ? width - (int)strlen(BUILD) - 9 - (int)strlen(up) - 3 : 1, "", up);
	lines_add(L, hdr);
}

/* less-like pager */
static void pager(term *t, lines_t *L, const char *title)
{
	if (t->cap) { for (int i = 0; i < L->n; i++) term_printf(t, "%s\n", L->l[i]); return; }   /* into a pipe: plain text */
	int top = 0, rows = t->rows - 1;
	char search[128] = "", msg[160] = "";
	term_puts(t, "\x1b[?1049h");
	for (;;) {
		if (top > L->n - rows) top = L->n - rows;
		if (top < 0) top = 0;
		int cap = (rows + 2) * (t->cols + 16) + 256, n = 0;
		char *out = malloc(cap);
		if (!out) break;
		for (int r = 0; r < rows; r++) {
			const char *line = top + r < L->n ? L->l[top + r] : "~";
			n += snprintf(out + n, cap - n, "\x1b[%d;1H", r + 1);         /* no line breaks: never scrolls */
			int len = strlen(line);
			if (len > t->cols - 1) len = t->cols - 1;
			int bold = top + r < L->n && line[0] >= 'A' && line[0] <= 'Z' && !strchr(line, '(') && !strchr(line, ' ');
			if (bold && n + 16 < cap) n += snprintf(out + n, cap - n, "\x1b[1m");
			if (n + len + 16 < cap) { memcpy(out + n, line, len); n += len; }
			if (bold) n += snprintf(out + n, cap - n, "\x1b[0m");
			n += snprintf(out + n, cap - n, "\x1b[K");
		}
		n += snprintf(out + n, cap - n, "\x1b[%d;1H", rows + 1);
		int pct = L->n ? (top + rows >= L->n ? 100 : (top + rows) * 100 / L->n) : 100;
		n += snprintf(out + n, cap - n, "\x1b[7m %s %s line %d (%s%d%%) (press q to quit)\x1b[0m\x1b[K",
		              title, msg[0] ? msg : "", top + 1, top + rows >= L->n ? "END " : "", pct);
		term_write(t, out, n);
		free(out);
		msg[0] = 0;
		int k = term_key(t);
		if (k < 0 || k == 'q' || k == 'Q' || k == 3) break;
		switch (k) {
		case ' ': case 'f': case 6: case K_PGDN: top += rows; break;
		case 'b': case 2: case K_PGUP: top -= rows; break;
		case 'd': case 4: top += rows / 2; break;
		case 'u': case 21: top -= rows / 2; break;
		case 'j': case 'e': case '\r': case '\n': case K_DOWN: top++; break;
		case 'k': case 'y': case K_UP: top--; break;
		case 'g': case '<': case K_HOME: top = 0; break;
		case 'G': case '>': case K_END: top = L->n; break;
		case '/': {
			int len = 0;
			for (;;) {
				char line[200];
				int w = snprintf(line, sizeof(line), "\x1b[%d;1H/%.*s\x1b[K", t->rows, len, search);
				term_write(t, line, w);
				int c = term_key(t);
				if (c < 0 || c == 27 || c == 3) { len = -1; break; }
				if (c == '\r' || c == '\n') break;
				if ((c == 127 || c == 8) && len) { len--; continue; }
				if (c >= 32 && c < 256 && len < (int)sizeof(search) - 1) search[len++] = c;
			}
			if (len < 0) break;
			search[len] = 0;
		}
		/* fall through: search from the next line */
		case 'n': {
			if (!search[0]) { snprintf(msg, sizeof(msg), "(no search yet)"); break; }
			int found = -1;
			for (int i = top + 1; i < L->n && found < 0; i++) if (strcasestr(L->l[i], search)) found = i;
			if (found < 0) snprintf(msg, sizeof(msg), "(pattern not found)");
			else top = found;
			break;
		}
		case 'N': {
			int found = -1;
			for (int i = top - 1; i >= 0 && found < 0 && search[0]; i--) if (strcasestr(L->l[i], search)) found = i;
			if (found >= 0) top = found; else snprintf(msg, sizeof(msg), "(pattern not found)");
			break;
		}
		}
	}
	term_puts(t, "\x1b[?1049l");
}

static void cmd_man(cmdctx *c)
{
	if (c->argc < 2) { term_puts(c->t, "What manual page do you want?\nFor example, try 'man man'.\n"); return; }
	for (int a = 1; a < c->argc; a++) {
		const char *name = command_name(c->argv[a]);
		if (!strcmp(c->argv[a], "man")) name = "man";
		const helpentry *h = NULL;
		for (int i = 0; i < NHELP; i++) if (!strcmp(helptab[i].name, name)) h = &helptab[i];
		if (!h) { term_err(c->t, "no manual entry for %s\n", c->argv[a]); continue; }
		lines_t L = {0};
		man_build(&L, h, c->t->crlf ? (c->t->cols < 200 ? c->t->cols : 200) : 80);
		if (c->t->crlf) {
			char title[64];
			snprintf(title, sizeof(title), "Manual page %s(1)", h->name);
			pager(c->t, &L, title);
		} else for (int i = 0; i < L.n; i++) term_printf(c->t, "%s\n", L.l[i]);   /* no terminal: just print */
		for (int i = 0; i < L.n; i++) free(L.l[i]);
		free(L.l);
	}
}

static void cmd_help(cmdctx *c)
{
	if (c->argc > 1) {
		if (!help_one(c->t, c->argv[1])) term_err(c->t, "no help for %s, type help for the list\n", c->argv[1]);
		return;
	}
	/* one command per line, so it fits a phone screen */
	for (int i = 0; i < NHELP; i++)
		term_printf(c->t, c->t->crlf && !c->t->cap ? THEME_BG(THEME_SLATE) THEME_FG(THEME_MINT) "%-10s" THEME_RESET " %s\n" : "%-10s %s\n",
		            helptab[i].name, helptab[i].what);
	term_puts(c->t, "Use man command for the manual, devices for device status, and ls / for folders. Tab completes names.\n");
}

static void cmd_log(cmdctx *c)
{
	int want = c->argc > 1 ? atoi(c->argv[1]) : c->t->rows - 2;
	if (want <= 0) want = 20;
	char *copy = malloc(LOG_SIZE + 1);
	if (!copy) return;
	LWP_MutexLock(log_lock);
	u32 n = log_fill, start = (log_pos + LOG_SIZE - log_fill) % LOG_SIZE;
	for (u32 i = 0; i < n; i++) copy[i] = logbuf[(start + i) % LOG_SIZE];
	LWP_MutexUnlock(log_lock);
	n = log_plain(copy, n);
	copy[n] = 0;
	char *p = copy + n;
	int seen = 0;
	if (p > copy && p[-1] == '\n') p--;
	while (p > copy && seen < want) { p--; if (*p == '\n') seen++; }
	if (*p == '\n') p++;
	term_puts(c->t, p);
	free(copy);
}

static void cmd_passwd(term *t);
static void cmd_date(term *t, int argc, char **argv);
static void cmd_hostname(term *t, int argc, char **argv);
static void cmd_gbp(term *t, int argc, char **argv);
static void cmd_screenshot(term *t, int argc, char **argv);
static void cmd_pad(term *t, int argc, char **argv);

/* reads a file from its card only, to compare card speeds and settings */
static void cmd_bench(cmdctx *c)
{
	char path[PATH_MAX_LEN];
	vfile vf;
	if (c->argc < 2) { term_err(c->t, "%s", "usage: bench file [MiB]\n"); return; }
	if (resolve(c, c->argv[1], path)) return;
	int r = v_open(path, &vf, c->s->fi, 0, 0);
	if (r) { term_err(c->t, "bench: %s: %s\n", path, errtext(r)); return; }
	u64 n = vf.size;
	if (c->argc > 2 && atoi(c->argv[2]) > 0 && (u64)atoi(c->argv[2]) << 20 < n) n = (u64)atoi(c->argv[2]) << 20;
	u64 t0 = gettime(), off = 0;
	while (!r && off < n && !term_interrupted(c->t)) {
		u32 k = n - off > IO_SIZE ? IO_SIZE : (u32)(n - off);
		r = v_read(&vf, c->s->buf, k, (u32)off);
		off += k;
	}
	v_close(&vf);
	u32 ms = diff_msec(t0, gettime());
	if (r) term_err(c->t, "bench: read error at %llu\n", (unsigned long long)off);
	else { char a[24], b[24], d[24]; term_printf(c->t, "%s in %s: %s\n", fmt_size(a, off), fmt_time(b, ms), fmt_speed(d, off, ms)); }
}
static void cmd_wget(cmdctx *c);
static void cmd_update(cmdctx *c);
static void update_ask(term *t);
static void cmd_unzip(cmdctx *c);
static void cmd_zip(cmdctx *c);
static void cmd_backup(cmdctx *c);

static int shell_run_one(term *t, char *line);

static void cmd_config(term *t, int argc, char **argv)
{
	char *text = malloc(CONF_MAX), v[96];
	if (!text) return;
	if (conf_text(text, CONF_MAX) < 0) snprintf(text, CONF_MAX, "%s", conf_default);
	if (argc < 2) { term_puts(t, text); free(text); return; }
	char sec[32], *key = strchr(argv[1], '.');
	if (!key || key - argv[1] >= (int)sizeof(sec)) { term_err(t, "%s", "usage: config [section.key [value]]\n"); free(text); return; }
	snprintf(sec, sizeof(sec), "%.*s", (int)(key - argv[1]), argv[1]);
	key++;
	if (argc == 2) {
		if (ini_get(text, sec, key, v, sizeof(v))) term_err(t, "%s.%s is not set\n", sec, key);
		else term_printf(t, "%s\n", v);
		free(text);
		return;
	}
	free(text);
	char val[96] = "";
	for (int i = 2; i < argc; i++) snprintf(val + strlen(val), sizeof(val) - strlen(val), "%s%s", i > 2 ? " " : "", argv[i]);
	if (strpbrk(val, ";\r\n") || conf_set(sec, key, val)) { term_err(t, "%s", "could not save the setting\n"); return; }
	term_printf(t, "%s.%s = %s. Saved; type restart to use it.\n", sec, key, val);
	log_info(LS_SETTINGS, "%s.%s changed", sec, key);
}

#define PIPE_MAX (1024 * 1024)

static int has_word(const char *s) { return s[strspn(s, " \t")] != 0; }

static int shell_run_redirect(term *t, char *line)
{
	char quote = 0, *end = NULL, *target = NULL;
	int append = 0;
	for (char *p = line; *p; p++) {
		if (shell_protected(&p, &quote)) continue;
		if (*p == '<' || (*p == '>' && end)) {
			term_err(t, "use one output redirection: > file or >> file\n");
			return 0;
		}
		if (*p == '>') {
			end = p;
			append = p[1] == '>';
			p += append;
			target = p + 1;
		}
	}
	if (!end) return shell_run_one(t, line);
	*end = 0;
	char *args[2], path[PATH_MAX_LEN], rest[PATH_MAX_LEN], backing[PATH_MAX_LEN];
	if (!has_word(line) || split_words(target, args, 2, NULL) != 1 || !args[0][0] ||
	    join_path(t->s->cwd, args[0], path) < 0) {
		term_err(t, "usage: command > file or command >> file\n");
		return 0;
	}
	flippyfileinfo *fi = memalign(32, sizeof(*fi));
	shell_output out = { .buf = memalign(32, 4096) };
	if (!out.buf || !fi) {
		term_err(t, "%s: out of memory\n", path);
		free(out.buf);
		free(fi);
		return 0;
	}
	ST_LOCK();
	int dev = split_path(path, rest);
	int r = FLIPPY_RESULT_WRITE_PROTECTED;
	if (dev >= 0 && (devices[dev].kind == DEV_FLIPPY || devices[dev].kind == DEV_FAT) &&
	    !vmc_resolve(dev, rest, backing)) {
		s64 size = append ? x_storage_filesize(dev, rest) : 0;
		if (size > UINT32_MAX) r = FLIPPY_RESULT_DENIED;
		else {
			out.off = size > 0 ? (u32)size : 0;
			r = x_open(path, &out.vf, fi, 1, out.off);
		}
	}
	ST_UNLOCK();
	int exit_shell = 0;
	if (r) term_err(t, "%s: %s\n", path, errtext(r));
	else {
		int xf = xfer_begin();
		t->output = &out;
		exit_shell = shell_run_one(t, line);
		t->output = NULL;
		output_flush(&out);
		if (v_close(&out.vf) || out.error) term_err(t, "%s: write error\n", path);
		xfer_end(xf);
		free_dirty();
	}
	free(fi);
	free(out.buf);
	return exit_shell;
}

/* "a | b | c": the output of each command is the input of the next (head, tail, grep, wc, sort, cat) */
static int shell_run_pipe(term *t, char *seg)
{
	char *stage[8];
	int n = 0;
	char quote = 0;
	stage[n++] = seg;
	for (char *p = seg; *p; p++) {
		if (shell_protected(&p, &quote)) continue;
		if (*p == '|') {
			if (n == 8) { term_err(t, "too many pipeline stages\n"); return 0; }
			*p = 0;
			stage[n++] = p + 1;
		}
	}
	for (int i = 0; i < n; i++)
		if (!has_word(stage[i])) { term_err(t, "empty pipeline stage\n"); return 0; }
	char *in = NULL;
	int inlen = 0, end = 0;
	for (int i = 0; i < n && !end && !t->closed; i++) {
		char *out = NULL;
		if (i < n - 1) {
			out = malloc(PIPE_MAX);
			if (!out) { term_err(t, "%s", "out of memory\n"); break; }
			t->cap = out;
			t->caplen = 0;
			t->capmax = PIPE_MAX;
		}
		t->pin = in;
		t->pinlen = inlen;
		t->failed = 0;
		end = shell_run_redirect(t, stage[i]);
		t->cap = NULL;
		t->pin = NULL;
		free(in);
		in = out;
		inlen = out ? t->caplen : 0;
	}
	free(in);
	return end;
}

/* head, tail, grep, wc, sort on text from a pipe or a file */
static int text_load(cmdctx *c, const char *arg, char **buf, int *len)
{
	char path[PATH_MAX_LEN];
	vfile vf;
	if (resolve(c, arg, path)) return -1;
	int r = v_open(path, &vf, c->s->fi, 0, 0);
	if (r) { term_err(c->t, "%s: %s\n", arg, errtext(r)); return -1; }
	u32 n = vf.size > PIPE_MAX ? PIPE_MAX : (u32)vf.size;
	*buf = malloc(n + 1);
	r = !*buf;
	for (u32 off = 0; !r && off < n; off += IO_SIZE) {
		u32 k = n - off > IO_SIZE ? IO_SIZE : n - off;
		if (v_read(&vf, c->s->buf, k, off)) r = 1;
		else memcpy(*buf + off, c->s->buf, k);
	}
	v_close(&vf);
	if (r) { free(*buf); term_err(c->t, "%s: read error\n", arg); return -1; }
	*len = n;
	return 0;
}

static int cmp_lines(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void text_filter(cmdctx *c, const char *cmd, const char *buf, int len, int nlines, const char *pat, int opt_i, int opt_v, int opt_c, int opt_n, int opt_r)
{
	term *t = c->t;
	int total = 0;
	for (int i = 0; i < len; i++) if (buf[i] == '\n') total++;
	if (len && buf[len - 1] != '\n') total++;
	if (!strcmp(cmd, "wc")) {
		int words = 0, inw = 0;
		for (int i = 0; i < len; i++) { int sp = isspace((unsigned char)buf[i]); if (!sp && !inw) words++; inw = !sp; }
		term_printf(t, "%7d %7d %7d\n", total, words, len);
		return;
	}
	char **lines = malloc(sizeof(char *) * (total + 1));
	char *copy = malloc(len + 1);
	if (!lines || !copy) { free(lines); free(copy); term_err(t, "%s", "out of memory\n"); return; }
	memcpy(copy, buf, len);
	copy[len] = 0;
	int k = 0;
	for (char *p = copy; *p && k < total; ) {
		lines[k++] = p;
		char *nl = strchr(p, '\n');
		if (!nl) break;
		*nl = 0;
		p = nl + 1;
	}
	for (int i = 0; i < k; i++) { int l = strlen(lines[i]); if (l && lines[i][l - 1] == '\r') lines[i][l - 1] = 0; }
	if (!strcmp(cmd, "sort")) {
		qsort(lines, k, sizeof(char *), cmp_lines);
		for (int i = 0; i < k && !term_interrupted(t); i++) term_printf(t, "%s\n", lines[opt_r ? k - 1 - i : i]);
	} else if (!strcmp(cmd, "grep")) {
		int hits = 0;
		for (int i = 0; i < k && !term_interrupted(t); i++) {
			int m = 0;
			for (const char *p = lines[i]; *p && !m; p++) m = opt_i ? !strncasecmp(p, pat, strlen(pat)) : !strncmp(p, pat, strlen(pat));
			if (!*pat) m = 1;
			if (m == opt_v) continue;
			hits++;
			if (opt_c) continue;
			if (opt_n) term_printf(t, "%d:%s\n", i + 1, lines[i]);
			else term_printf(t, "%s\n", lines[i]);
		}
		if (opt_c) term_printf(t, "%d\n", hits);
		if (!hits) t->failed = 1;                      /* like grep: nothing found = failure, for && */
	} else {
		int from = !strcmp(cmd, "tail") && k > nlines ? k - nlines : 0;
		for (int i = from; i < k && (i - from) < nlines && !term_interrupted(t); i++) term_printf(t, "%s\n", lines[i]);
	}
	free(lines);
	free(copy);
}

static void cmd_text(cmdctx *c)
{
	const char *cmd = c->argv[0];
	int nlines = 10, opt_i = 0, opt_v = 0, opt_c = 0, opt_n = 0, opt_r = 0, i = 1;
	const char *pat = NULL;
	for (; i < c->argc && c->argv[i][0] == '-' && c->argv[i][1]; i++) {
		const char *o = c->argv[i];
		if (!strcmp(cmd, "tail") && !strcmp(o, "-f")) { term_err(c->t, "tail -f needs a file, not a pipe\n"); return; }
		if (!strcmp(o, "-n") && strcmp(cmd, "grep") && i + 1 < c->argc) nlines = atoi(c->argv[++i]);
		else if (isdigit((unsigned char)o[1])) nlines = atoi(o + 1);
		else for (const char *q = o + 1; *q; q++) {
			const char *known = !strcmp(cmd, "grep") ? "ivcn" : !strcmp(cmd, "sort") ? "r" : "";
			if (!strchr(known, *q)) { term_err(c->t, "%s: unknown option -%c (see help %s)\n", cmd, *q, cmd); return; }
			if (*q == 'i') opt_i = 1; else if (*q == 'v') opt_v = 1; else if (*q == 'c') opt_c = 1;
			else if (*q == 'n') opt_n = 1; else if (*q == 'r') opt_r = 1;
		}
	}
	if (!strcmp(cmd, "grep")) {
		if (i >= c->argc) { term_err(c->t, "%s", "usage: grep [-i] [-v] [-c] [-n] text [file...]\n"); return; }
		pat = c->argv[i++];
	}
	if (nlines <= 0) nlines = 10;
	if (i >= c->argc) {
		if (!c->t->pin) { term_err(c->t, "usage: %s [options] file, or: command | %s\n", cmd, cmd); return; }
		text_filter(c, cmd, c->t->pin, c->t->pinlen, nlines, pat, opt_i, opt_v, opt_c, opt_n, opt_r);
		return;
	}
	for (; i < c->argc; i++) {
		char *buf;
		int len;
		if (text_load(c, c->argv[i], &buf, &len)) continue;
		text_filter(c, cmd, buf, len, nlines, pat, opt_i, opt_v, opt_c, opt_n, opt_r);
		free(buf);
	}
}

static int shell_run(term *t, char *line)
{
	char *p = line;
	char op = ';';
	t->failed = 0;
	while (has_word(p)) {
		char *seg = p;
		char quote = 0, next = ';';
		while (*p) {
			if (shell_protected(&p, &quote)) { p++; continue; }
			if (*p == ';') { *p++ = 0; break; }
			if ((*p == '&' || *p == '|') && p[1] == *p) { next = *p; *p = 0; p += 2; break; }
			p++;
		}
		if (quote || !has_word(seg) || (next != ';' && !has_word(p))) {
			term_err(t, "shell syntax error\n");
			t->failed = 2;
			break;
		}
		if (op == ';' || (op == '&' && !t->failed) || (op == '|' && t->failed)) {
			t->failed = 0;
			if (shell_run_pipe(t, seg)) return 1;
		}
		op = next;
	}
	return 0;
}

/* Runs one command. Returns 1 when the shell should end. */
static int shell_run_one(term *t, char *line)
{
	char *argv[40];
	u8 wild[LINE_MAX_LEN];
	int argc = split_words(line, argv, 40, wild);
	if (argc < 0) { term_err(t, "too many arguments\n"); return 0; }
	if (!argc) return 0;
	cmdctx c = { t, t->s, argc, argv, line, wild };
	int long_ls = !strcmp(argv[0], "ll");
	const char *cmd = command_name(argv[0]);
	session *s = t->s;

	/* "command --help" or "command -h": help for that command, whatever it is */
	for (int i = 1; i < argc; i++) {
		int human = !strcmp(cmd, "ls") || !strcmp(cmd, "du") || !strcmp(cmd, "df");
		if (!strcmp(argv[i], "--help") || (!human && !strcmp(argv[i], "-h"))) {
			if (!help_one(t, cmd)) term_err(t, "%s: unknown command (try help)\n", cmd);
			return 0;
		}
	}
	if (!strcmp(cmd, "exit")) return 1;
	else if (!strcmp(cmd, "help")) cmd_help(&c);
	else if (!strcmp(cmd, "man")) cmd_man(&c);
	else if (!strcmp(cmd, "ls")) {
		if (long_ls && argc >= (int)(sizeof(argv) / sizeof(argv[0]))) term_err(t, "ll: too many arguments\n");
		else { if (long_ls) argv[c.argc++] = "-l"; cmd_ls(&c); }
	}
	else if (!strcmp(cmd, "cd")) cmd_cd(&c);
	else if (!strcmp(cmd, "pwd")) term_printf(t, "%s\n", s->cwd);
	else if (!strcmp(cmd, "echo")) { for (int i = 1; i < argc; i++) term_printf(t, "%s%s", argv[i], i + 1 < argc ? " " : ""); term_puts(t, "\n"); }
	else if (!strcmp(cmd, "cat") && argc == 1 && t->pin) term_write(t, t->pin, t->pinlen);
	else if (!strcmp(cmd, "cat")) {
		if (argc == 1) term_err(t, "usage: cat file... or command | cat\n");
		for (int i = 1; i < argc; i++) show_file(&c, argv[i], 0, 0, 0, 0, NULL);
	}
	else if (!strcmp(cmd, "grep") || !strcmp(cmd, "wc") || !strcmp(cmd, "sort") || ((!strcmp(cmd, "head") || !strcmp(cmd, "tail")) && t->pin)) cmd_text(&c);
	else if (!strcmp(cmd, "head") || !strcmp(cmd, "tail")) {
		u32 n = 10;
		int i = 1, follow = 0;
		for (; i < argc; i++) {
			if (!strcmp(argv[i], "-f") && cmd[0] == 't') follow = 1;
			else if (i + 1 < argc && !strcmp(argv[i], "-n")) n = atoi(argv[++i]);
			else if (argv[i][0] == '-' && isdigit((u8)argv[i][1])) n = atoi(argv[i] + 1);
			else break;
		}
		if (i >= argc) term_err(t, "usage: %s [-n lines] file\n", cmd);
		else if (follow && i + 1 != argc) term_err(t, "tail -f needs exactly one file\n");
		else if (follow) follow_file(&c, argv[i], n ? n : 10);
		else for (; i < argc; i++) show_file(&c, argv[i], cmd[0] == 'h' ? 1 : 2, n ? n : 10, 0, 0, NULL);
	}
	else if (!strcmp(cmd, "hexdump")) {
		u32 off = 0, len = 256;
		int i = 1;
		while (i + 1 < argc && argv[i][0] == '-') {
			if (!strcmp(argv[i], "-s")) off = strtoul(argv[i + 1], NULL, 0);
			else if (!strcmp(argv[i], "-n")) len = strtoul(argv[i + 1], NULL, 0);
			i += 2;
		}
		if (i >= argc) term_err(t, "%s", "usage: hexdump [-s offset] [-n length] file   (default: first 256 bytes)\n");
		else show_file(&c, argv[i], 3, 0, off, len, NULL);
	}
	else if (!strcmp(cmd, "md5sum")) { if (argc < 2) term_err(t, "%s", "usage: md5sum file...\n"); cmd_sum(&c, 1); }
	else if (!strcmp(cmd, "crc32")) { if (argc < 2) term_err(t, "%s", "usage: crc32 file...\n"); cmd_sum(&c, 0); }
	else if (!strcmp(cmd, "cp")) cmd_cpmv(&c, 0);
	else if (!strcmp(cmd, "mv")) cmd_cpmv(&c, 1);
	else if (!strcmp(cmd, "rm")) cmd_rm(&c, 0);
	else if (!strcmp(cmd, "rmdir")) cmd_rm(&c, 1);
	else if (!strcmp(cmd, "mkdir")) cmd_mkdir(&c);
	else if (!strcmp(cmd, "touch")) cmd_touch(&c);
	else if (!strcmp(cmd, "vi")) {
		if (argc != 2) term_err(t, "%s", "usage: vi file\n");
		else { char path[PATH_MAX_LEN]; if (!resolve(&c, argv[1], path)) vi_edit(t, path); }
	}
	else if (!strcmp(cmd, "df")) {
		if (argc == 1 || (argc == 2 && !strcmp(argv[1], "-h"))) cmd_df(&c);
		else term_err(t, "usage: df [-h]\n");
	}
	else if (!strcmp(cmd, "find") || !strcmp(cmd, "du")) cmd_walk(&c, cmd[0] == 'd');
	else if (!strcmp(cmd, "devices")) site_devices(s);
	else if (!strcmp(cmd, "rescan")) { v_rescan(); site_info(s); }
	else if (!strcmp(cmd, "info")) site_info(s);
	else if (!strcmp(cmd, "log")) cmd_log(&c);
	else if (!strcmp(cmd, "format")) {
		char arg[64] = "";
		for (int i = 1, used = 0; i < argc && used < (int)sizeof(arg) - 1; i++)       /* never past the buffer, however many words a client types */
			used += snprintf(arg + used, sizeof(arg) - used, "%s%.20s", i > 1 ? " " : "", argv[i]);
		site_format(s, arg);
	}
	else if (!strcmp(cmd, "run")) {
		int force = argc == 3 && !strcasecmp(argv[2], "force");
		char msg[200], note[120], typed[PATH_MAX_LEN + 16];
		exit_force ef;
		if (argc != 2 && !force) term_err(t, "%s", "usage: run file.dol [force]\n");
		else {
			snprintf(typed, sizeof(typed), "run %s", argv[1]);
			if (exit_gate(s->peer, typed, force, 0, msg, sizeof(msg), note, sizeof(note), &ef)) term_err(t, "%s\n", msg);
			else site_run(s, argv[1], &ef);
		}
	}
	else if (!strcmp(cmd, "reboot") || !strcmp(cmd, "stop")) {
		int force = argc == 2 && !strcasecmp(argv[1], "force");
		char msg[200], note[120];
		exit_force ef;
		if (argc != 1 && !force) term_err(t, "usage: %s [force]\n", cmd);
		else if (exit_gate(s->peer, cmd, force, 0, msg, sizeof(msg), note, sizeof(note), &ef)) term_err(t, "%s\n", msg);
		else if (!strcmp(cmd, "reboot")) { if (request_action_f(ACT_REBOOT, NULL, 0, NULL, &ef)) term_printf(t, "%s%s.\n", saves_writing && !note[0] ? "Resetting the console after the save write that is running" : "Resetting the console", note); }
		else if (request_action_f(ACT_EXIT, NULL, 0, NULL, &ef)) term_printf(t, "%s%s.\n", saves_writing && !note[0] ? "Leaving gcremote after the save write that is running" : "Leaving gcremote", note);
	}
	else if (!strcmp(cmd, "uptime")) { char tm[24]; term_printf(t, "up %s\n", fmt_time(tm, now_ms())); }
	else if (!strcmp(cmd, "date")) cmd_date(t, argc, argv);
	else if (!strcmp(cmd, "hostname")) cmd_hostname(t, argc, argv);
	else if (!strcmp(cmd, "gbp")) cmd_gbp(t, argc, argv);
	else if (!strcmp(cmd, "screenshot")) cmd_screenshot(t, argc, argv);
	else if (!strcmp(cmd, "pad")) cmd_pad(t, argc, argv);
	else if (!strcmp(cmd, "bench")) cmd_bench(&c);
	else if (!strcmp(cmd, "wget")) cmd_wget(&c);
	else if (!strcmp(cmd, "update")) cmd_update(&c);
	else if (!strcmp(cmd, "unzip")) cmd_unzip(&c);
	else if (!strcmp(cmd, "zip")) cmd_zip(&c);
	else if (!strcmp(cmd, "backup")) cmd_backup(&c);
	else if (!strcmp(cmd, "clear")) term_puts(t, "\x1b[2J\x1b[H");
	else if (!strcmp(cmd, "passwd")) cmd_passwd(t);
	else if (!strcmp(cmd, "config")) cmd_config(t, argc, argv);
	else if (!strcmp(cmd, "restart")) {
		int force = argc == 2 && !strcasecmp(argv[1], "force");
		char msg[200], note[120];
		exit_force ef;
		if (argc != 1 && !force) term_err(t, "%s", "usage: restart [force]\n");
		else if (exit_gate(s->peer, "restart", force, 0, msg, sizeof(msg), note, sizeof(note), &ef)) term_err(t, "%s\n", msg);
		else {
			const char *why = restart_self(s->fi, &ef);
			if (why) term_err(t, "restart: %s\n", why);
			else term_printf(t, "%s%s.\n", saves_writing && !note[0] ? "Restarting gcremote after the save write that is running" : "Restarting gcremote", note);
		}
	}
	else { term_err(t, "%s: unknown command (try help)\n", cmd); t->failed = 1; }
	return 0;
}

/* ---------- line editing ---------- */

static void rl_redraw(term *t, const char *prompt, const char *buf, int len, int pos)
{
	char out[LINE_MAX_LEN + 300];
	int n = snprintf(out, sizeof(out), "\r%s", prompt);
	memcpy(out + n, buf, len);
	n += len;
	n += snprintf(out + n, sizeof(out) - n, "\x1b[K");
	if (len - pos > 0) n += snprintf(out + n, sizeof(out) - n, "\x1b[%dD", len - pos);
	term_write(t, out, n);
}

/* Tab: complete the last word against the names in its folder. */
static void rl_complete(term *t, char *buf, int *len, int *pos, const char *prompt)
{
	if (*pos != *len) return;
	int start = *len;
	while (start > 0 && buf[start - 1] != ' ') start--;
	char word[LINE_MAX_LEN];
	memcpy(word, buf + start, *len - start);
	word[*len - start] = 0;
	char *slash = strrchr(word, '/');
	char dirpart[LINE_MAX_LEN], prefix[LINE_MAX_LEN], dirpath[PATH_MAX_LEN];
	if (slash) {
		int dl = slash - word + 1;
		memcpy(dirpart, word, dl);
		dirpart[dl] = 0;
		strcpy(prefix, slash + 1);
	} else { dirpart[0] = 0; strcpy(prefix, word); }
	if (join_path(t->s->cwd, dirpart, dirpath) < 0) return;
	dirlist dl = {0};
	if (v_listdir(dirpath, &dl)) { free(dl.e); return; }
	int plen = strlen(prefix), matches = 0, common = -1;
	const fentry *first = NULL;
	for (int i = 0; i < dl.n; i++) {
		if (strncasecmp(dl.e[i].name, prefix, plen)) continue;
		if (!first) { first = &dl.e[i]; common = strlen(first->name); }
		else {
			int k = 0;
			while (k < common && tolower((unsigned char)first->name[k]) == tolower((unsigned char)dl.e[i].name[k])) k++;
			common = k;
		}
		matches++;
	}
	if (matches == 1 || (matches > 1 && common > plen)) {
		char add[300];
		int n = 0;
		for (int k = plen; k < common && n < 280; k++) {
			char ch = first->name[k];
			if (strchr(" \t\\'\"|&;<>*", ch)) add[n++] = '\\';
			add[n++] = ch;
		}
		if (matches == 1) add[n++] = first->isdir ? '/' : ' ';
		add[n] = 0;
		/* the typed prefix may differ in case: replace it with the real name's case */
		if (*len + n < LINE_MAX_LEN - 1) {
			memcpy(buf + *len, add, n);
			*len += n;
			*pos = *len;
		}
		rl_redraw(t, prompt, buf, *len, *pos);
	} else if (matches > 1) {
		term_puts(t, "\n");
		for (int i = 0; i < dl.n; i++)
			if (!strncasecmp(dl.e[i].name, prefix, plen)) term_printf(t, "%s%s  ", dl.e[i].name, dl.e[i].isdir ? "/" : "");
		term_puts(t, "\n");
		rl_redraw(t, prompt, buf, *len, *pos);
	}
	free(dl.e);
}

/* Returns the line length, or -1 when the connection ended. */
static int shell_readline(term *t, const char *prompt, char *buf)
{
	int len = 0, pos = 0, hist = t->nhist;
	char saved[LINE_MAX_LEN] = "";
	term_puts(t, prompt);
	for (;;) {
		int k = term_key(t);
		if (k < 0) return -1;
		if (k == '\r' || k == '\n') { term_puts(t, "\n"); break; }
		if (k == 3) { term_puts(t, "^C\n"); len = 0; break; }
		if (k == 4 && len == 0) { term_puts(t, "exit\n"); strcpy(buf, "exit"); return 4; }
		if (k == 12) { term_puts(t, "\x1b[2J\x1b[H"); rl_redraw(t, prompt, buf, len, pos); continue; }
		if (k == 127 || k == 8) {
			if (pos > 0) { memmove(buf + pos - 1, buf + pos, len - pos); pos--; len--; rl_redraw(t, prompt, buf, len, pos); }
			continue;
		}
		if (k == K_DEL) { if (pos < len) { memmove(buf + pos, buf + pos + 1, len - pos - 1); len--; rl_redraw(t, prompt, buf, len, pos); } continue; }
		if (k == K_LEFT) { if (pos > 0) { pos--; term_puts(t, "\x1b[D"); } continue; }
		if (k == K_RIGHT) { if (pos < len) { pos++; term_puts(t, "\x1b[C"); } continue; }
		if (k == K_HOME || k == 1) { pos = 0; rl_redraw(t, prompt, buf, len, pos); continue; }
		if (k == K_END || k == 5) { pos = len; rl_redraw(t, prompt, buf, len, pos); continue; }
		if (k == 21) { len = pos = 0; rl_redraw(t, prompt, buf, len, pos); continue; }     /* Ctrl-U */
		if (k == K_UP || k == K_DOWN) {
			if (k == K_UP && hist > 0) { if (hist == t->nhist) { memcpy(saved, buf, len); saved[len] = 0; } hist--; }
			else if (k == K_DOWN && hist < t->nhist) hist++;
			else continue;
			const char *src = hist == t->nhist ? saved : t->hist[hist % HIST_LEN];
			len = pos = strlen(src);
			memcpy(buf, src, len);
			rl_redraw(t, prompt, buf, len, pos);
			continue;
		}
		if (k == '\t') { rl_complete(t, buf, &len, &pos, prompt); continue; }
		if (k >= 32 && k < 256 && k != 127 && len < LINE_MAX_LEN - 1) {
			memmove(buf + pos + 1, buf + pos, len - pos);
			buf[pos++] = k;
			len++;
			if (pos == len) term_write(t, &buf[pos - 1], 1);
			else rl_redraw(t, prompt, buf, len, pos);
		}
	}
	buf[len] = 0;
	if (len && (t->nhist == 0 || strcmp(t->hist[(t->nhist - 1) % HIST_LEN], buf))) {
		strcpy(t->hist[t->nhist % HIST_LEN], buf);
		t->nhist++;
		if (t->nhist >= 2 * HIST_LEN) {                 /* keep the counter small, history intact */
			char tmp[HIST_LEN][LINE_MAX_LEN];
			for (int i = 0; i < HIST_LEN; i++) strcpy(tmp[i], t->hist[(t->nhist - HIST_LEN + i) % HIST_LEN]);
			memcpy(t->hist, tmp, sizeof(tmp));
			t->nhist = HIST_LEN;
		}
	}
	return len;
}

/* ---------- the session ---------- */

static void shell_loop(term *t)
{
	session *s = t->s;
	term_printf(t, THEME_BG(THEME_SLATE) THEME_FG(THEME_TEXT) " gcremote v%s%s " THEME_RESET " SSH %s | help: commands\n",
	            VERSION, BUILD_MARK, localip);
	update_ask(t);
	char line[LINE_MAX_LEN], prompt[PATH_MAX_LEN + 96];
	for (;;) {
		char folder[PATH_MAX_LEN];
		snprintf(folder, sizeof(folder), "%s", s->cwd);
		for (char *p = folder; *p; p++) if ((unsigned char)*p < 32 || (unsigned char)*p == 127) *p = '?';
		snprintf(prompt, sizeof(prompt), THEME_BG(THEME_SLATE) THEME_FG(THEME_TEXT) "gcremote:%s" THEME_FG(THEME_MINT) "$" THEME_RESET " ", folder);
		int n = shell_readline(t, prompt, line);
		if (n < 0) break;
		s->in_cmd = 1;
		int end = shell_run(t, line);
		s->in_cmd = 0;
		s->last_cmd = now_ms();
		if (end || t->closed || quitting) break;
	}
	if (quitting && !t->closed) term_puts(t, "\ngcremote is stopping or restarting.\n");
}
