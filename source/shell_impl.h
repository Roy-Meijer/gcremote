/*
 * shell_impl.h - interactive shell for gcremote (telnet on port 23, also used by SSH).
 * Included into main.c after the session code, so the Makefile does not build it alone.
 */

#define SHELL_PORT      23
#define MAX_SHELLS      1
#define HIST_LEN        16
#define LINE_MAX_LEN    512

enum { K_UP = 1000, K_DOWN, K_LEFT, K_RIGHT, K_HOME, K_END, K_DEL, K_PGUP, K_PGDN };

typedef struct term {
	session *s;
	s32 sock;
	int cols, rows;
	int telnet;                  /* input needs telnet decoding */
	int crlf;                    /* write "\r\n" for "\n" (a terminal); 0 for ssh exec without a pty */
	/* transport: read up to n bytes, waiting at most ms (-1: until data); >0 bytes, 0 timeout, <0 closed */
	int (*rawrecv)(struct term *t, u8 *buf, int n, int ms);
	int (*rawsend)(struct term *t, const void *buf, int n);
	void *ssh;                   /* WOLFSSH* for ssh sessions */
	int ssh_odd;                 /* unexpected read results in a row */
	int io_wait;                 /* used by the ssh socket callback */
	/* telnet input decoder */
	u8 raw[512];
	int rawlen, rawpos;
	int tn_state, tn_cr;
	u8 sb[16];
	int sblen;
	/* decoded bytes waiting to be read */
	u8 in[512];
	int inlen, inpos;
	int closed;
	int failed;                  /* the last command reported an error (for &&) */
	char *cap;                   /* output of a command before | goes here instead of the terminal */
	int caplen, capmax;
	const char *pin;             /* and is the input of the command after it */
	int pinlen;
	char hist[HIST_LEN][LINE_MAX_LEN];
	int nhist;
} term;

static session shells[MAX_SHELLS];

/* ---------- output ---------- */

static void term_write(term *t, const void *data, int n)
{
	if (t->closed || n <= 0) return;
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
		if (t->crlf && !t->cap) term_write(t, "\r\n", 2);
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
	term_puts(t, buf);
	t->failed = 1;
}

/* used by reply() when a session belongs to the shell */
static void term_line(term *t, const char *text)
{
	term_puts(t, text);
	term_puts(t, "\n");
}

/* ---------- telnet input ---------- */

#define IAC  255
#define DONT 254
#define DO   253
#define WONT 252
#define WILL 251
#define SB   250
#define SE   240
#define OPT_ECHO 1
#define OPT_SGA  3
#define OPT_NAWS 31

static void tn_decode(term *t)
{
	while (t->rawpos < t->rawlen && t->inlen < (int)sizeof(t->in)) {
		u8 c = t->raw[t->rawpos++];
		switch (t->tn_state) {
		case 0:
			if (c == IAC) { t->tn_state = 1; break; }
			if (t->tn_cr) { t->tn_cr = 0; if (c == '\n' || c == 0) break; }   /* CR LF / CR NUL = one Enter */
			if (c == '\r') { t->tn_cr = 1; c = '\r'; }
			t->in[t->inlen++] = c;
			break;
		case 1:                                   /* after IAC */
			if (c == IAC) { t->in[t->inlen++] = IAC; t->tn_state = 0; }
			else if (c >= WILL && c <= DONT) t->tn_state = 2;
			else if (c == SB) { t->tn_state = 3; t->sblen = 0; }
			else t->tn_state = 0;
			break;
		case 2:                                   /* option byte after WILL/WONT/DO/DONT */
			t->tn_state = 0;
			break;
		case 3:                                   /* subnegotiation data */
			if (c == IAC) t->tn_state = 4;
			else if (t->sblen < (int)sizeof(t->sb)) t->sb[t->sblen++] = c;
			break;
		case 4:
			if (c == SE) {
				if (t->sblen >= 5 && t->sb[0] == OPT_NAWS) {
					int w = t->sb[1] << 8 | t->sb[2], h = t->sb[3] << 8 | t->sb[4];
					if (w >= 20 && w <= 400) t->cols = w;
					if (h >= 5 && h <= 200) t->rows = h;
				}
				t->tn_state = 0;
			} else {
				if (t->sblen < (int)sizeof(t->sb)) t->sb[t->sblen++] = c;   /* IAC IAC inside SB */
				t->tn_state = 3;
			}
			break;
		}
	}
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
		if (t->rawpos < t->rawlen) { tn_decode(t); continue; }
		int wait = 1000;
		if (ms >= 0) {
			int left = ms - (int)diff_msec(start, gettime());
			if (left <= 0) return 0;
			if (left < wait) wait = left;
		}
		int r = t->rawrecv(t, t->telnet ? t->raw : t->in, t->telnet ? (int)sizeof(t->raw) : (int)sizeof(t->in), wait);
		if (r < 0) { t->closed = 1; return -1; }
		if (r == 0) continue;
		if (t->telnet) { t->rawlen = r; t->rawpos = 0; tn_decode(t); }
		else { t->inlen = r; t->inpos = 0; }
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
	if (term_poll(t, 0) <= 0) return t->closed;
	for (int i = t->inpos; i < t->inlen; i++)
		if (t->in[i] == 3) { t->inpos = t->inlen = 0; return 1; }
	return 0;
}


/* ---------- small helpers ---------- */

static const char *errtext(int r)
{
	static char buf[64];
	switch (r) {
	case FLIPPY_RESULT_DISK_ERR: return "card error";
	case FLIPPY_RESULT_NOT_READY: return "card not ready";
	case FLIPPY_RESULT_NO_FILE: return "no such file";
	case FLIPPY_RESULT_NO_PATH: return "no such folder";
	case FLIPPY_RESULT_INVALID_NAME: return "invalid name";
	case FLIPPY_RESULT_DENIED: return "not allowed";
	case FLIPPY_RESULT_EXIST: return "already exists";
	case FLIPPY_RESULT_NOT_ENOUGH_CORE: return "out of memory";
	case FLIPPY_RESULT_TOO_MANY_OPEN_FILES: return "too many open files";
	case FLIPPY_RESULT_LOCKED: return "busy: the FlippyDrive and the disc share one bus, each is free again 20 s after the other was last used";
	case MC_RESULT_NO_BACKUP: return "could not make a backup of the save, so nothing was changed";
	case GBA_RESULT_BUSY: case GBA_RESULT_SIZE: case GBA_RESULT_LINK: return refusal_text(r);
	}
	if (r >= 100) return strerror(r - 100);
	snprintf(buf, sizeof(buf), "error %d", r);
	return buf;
}

static const char *base_name(const char *path)
{
	const char *b = strrchr(path, '/');
	return b ? b + 1 : path;
}

static int is_card_root(const char *path)
{
	char rest[PATH_MAX_LEN];
	return !strcmp(path, "/") || (split_path(path, rest) >= 0 && !strcmp(rest, "/"));
}

/* Split a command line into words; "double quotes" and backslash keep spaces. */
static int split_words(char *line, char **argv, int max)
{
	int n = 0;
	char *in = line, *out = line;
	while (*in && n < max) {
		while (*in == ' ' || *in == '\t') in++;
		if (!*in) break;
		argv[n++] = out;
		int quote = 0;
		while (*in && (quote || (*in != ' ' && *in != '\t'))) {
			if (*in == '"') { quote = !quote; in++; continue; }
			if (*in == '\\' && in[1]) in++;
			*out++ = *in++;
		}
		if (*in) in++;
		*out++ = 0;
	}
	return n;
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

typedef struct { term *t; session *s; int argc; char **argv; } cmdctx;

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

static void cmd_ls(cmdctx *c)
{
	int longfmt = 0, all = 0, first = 1, nargs = 0;
	const char *args[40];
	char path[PATH_MAX_LEN];
	for (int i = 1; i < c->argc; i++) {
		if (c->argv[i][0] == '-' && c->argv[i][1]) { longfmt |= strchr(c->argv[i], 'l') != NULL; all |= strchr(c->argv[i], 'a') != NULL; }
		else args[nargs++] = c->argv[i];
	}
	if (!nargs) args[nargs++] = NULL;
	for (int i = 0; i < nargs; i++) {
		const char *arg = args[i];
		if (resolve(c, arg ? arg : "", path)) continue;
		if (!v_isdir(path)) {
			s64 sz = v_filesize(path);
			if (sz < 0) term_err(c->t, "ls: %s: no such file or folder\n", arg ? arg : path);
			else if (longfmt) term_printf(c->t, "%12lld  %s\n", (long long)sz, arg);
			else term_printf(c->t, "%s\n", arg);
			continue;
		}
		dirlist dl = {0};
		int r = v_listdir(path, &dl);
		if (r) { term_err(c->t, "ls: %s: %s\n", path, r < 0 ? "out of memory" : errtext(r)); free(dl.e); continue; }
		if (!all) dirlist_drop_hidden(&dl);
		if (dl.n) qsort(dl.e, dl.n, sizeof(fentry), cmp_entries);
		if (nargs > 1) term_printf(c->t, "%s%s:\n", first ? "" : "\n", path);
		first = 0;
		if (longfmt) {
			for (int k = 0; k < dl.n && !term_interrupted(c->t); k++) {
				fentry *e = &dl.e[k];
				if (e->isdir) term_printf(c->t, "%04d-%02d-%02d         <dir>  %s/\n", e->year, e->mon, e->day, e->name);
				else term_printf(c->t, "%04d-%02d-%02d  %12llu  %s\n", e->year, e->mon, e->day, (unsigned long long)e->size, e->name);
			}
		} else {
			int w = 1;
			for (int k = 0; k < dl.n; k++) { int l = strlen(dl.e[k].name) + (dl.e[k].isdir ? 1 : 0); if (l > w) w = l; }
			w += 2;
			int per = c->t->cap ? 1 : c->t->cols / w;      /* one name per line into a pipe */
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
static void show_file(cmdctx *c, const char *arg, int mode, u32 nlines, u32 hoff, u32 hlen)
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
	if (mode == 2) tailbuf = malloc(65537);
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
}

static void cmd_sum(cmdctx *c, int md5)
{
	for (int i = 1; i < c->argc; i++) {
		char path[PATH_MAX_LEN];
		vfile vf;
		if (resolve(c, c->argv[i], path)) continue;
		int r = v_open(path, &vf, c->s->fi, 0, 0);
		if (r) { term_err(c->t, "%s: %s\n", c->argv[i], errtext(r)); continue; }
		md5ctx m;
		md5_init(&m);
		u32 crc = 0;
		u64 off = 0, t0 = gettime(), shown = 0;
		int stop = 0;
		while (off < vf.size && !stop) {
			u32 n = vf.size - off > IO_SIZE ? IO_SIZE : (u32)(vf.size - off);
			if (v_read(&vf, c->s->buf, n, (u32)off)) { term_err(c->t, "%s: read error\n", c->argv[i]); stop = 2; break; }
			if (md5) md5_update(&m, c->s->buf, n); else crc = crc32_update(crc, c->s->buf, n);
			off += n;
			if (vf.size > 8 * 1024 * 1024 && diff_msec(shown, gettime()) > 2000) {
				shown = gettime();
				term_printf(c->t, "\r%s: %llu%%", c->argv[i], (unsigned long long)(off * 100 / vf.size));
			}
			if (term_interrupted(c->t)) stop = 1;
		}
		v_close(&vf);
		if (vf.size > 8 * 1024 * 1024) term_puts(c->t, "\r\x1b[K");
		if (stop == 1) { term_puts(c->t, "^C\n"); return; }
		if (stop) continue;
		if (md5) {
			u8 d[16];
			md5_final(&m, d);
			char hex[33];
			for (int k = 0; k < 16; k++) sprintf(hex + 2 * k, "%02x", d[k]);
			term_printf(c->t, "%s  %s\n", hex, c->argv[i]);
		} else term_printf(c->t, "%08x  %s\n", crc, c->argv[i]);
		u32 ms = diff_msec(t0, gettime());
		if (vf.size > 8 * 1024 * 1024 && ms) term_printf(c->t, "  (%llu MB in %u s)\n", (unsigned long long)(vf.size >> 20), ms / 1000);
	}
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
		if (is_card_root(path)) { term_err(c->t, "%s: a card itself cannot be removed\n", c->argv[i]); continue; }
		int isdir = v_isdir(path);
		if (!isdir && !v_exists(path)) { term_err(c->t, "%s: no such file or folder\n", c->argv[i]); continue; }
		if (dirs_only && !isdir) { term_err(c->t, "%s: not a folder\n", c->argv[i]); continue; }
		if (!dirs_only && isdir && !recursive) { term_err(c->t, "%s: is a folder (use rm -r or rmdir)\n", c->argv[i]); continue; }
		int r = recursive ? remove_tree(c, path, 0) : v_delete(path);
		say("[%d] shell rm%s %s -> %d\n", c->s->id, recursive ? " -r" : "", path, r);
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
			for (char *p = strchr(path + 1, '/'); ; p = strchr(p + 1, '/')) {
				if (p) *p = 0;
				if (!v_isdir(path)) {
					int r = v_mkdir(path);
					if (r && !v_isdir(path)) { term_err(c->t, "mkdir: %s: %s\n", path, errtext(r)); break; }
				}
				if (!p) break;
				*p = '/';
			}
		} else {
			int r = v_mkdir(path);
			if (r) term_err(c->t, "mkdir: %s: %s\n", c->argv[i], errtext(r));
		}
		say("[%d] shell mkdir %s\n", c->s->id, path);
	}
	if (!n) term_err(c->t, "%s", "usage: mkdir [-p] <folder>...\n");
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
		char src[PATH_MAX_LEN], to[PATH_MAX_LEN];
		if (resolve(c, args[i], src)) continue;
		if (dst_dir) {
			if (snprintf(to, sizeof(to), "%s%s%s", dst, strcmp(dst, "/") ? "/" : "", base_name(src)) >= (int)sizeof(to)) {
				term_err(c->t, "%s: path too long\n", name);
				continue;
			}
		} else strcpy(to, dst);
		if (is_card_root(src)) { term_err(c->t, "%s: %s is a whole card\n", name, args[i]); continue; }
		u64 t0 = gettime();
		int r = move ? do_rename(c->s, src, to) : do_copy(c->s, src, to);
		say("[%d] shell %s %s -> %s: %d\n", c->s->id, name, src, to, r);
		if (r) term_err(c->t, "%s: %s -> %s: %s\n", name, args[i], to, errtext(r));
		else if (diff_msec(t0, gettime()) > 3000) term_printf(c->t, "%s: %s done in %u s\n", name, base_name(src), diff_msec(t0, gettime()) / 1000);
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

static void cmd_netstat(cmdctx *c)
{
#ifndef GCREMOTE_HOST
	extern struct bba_stats { u64 tx_wait, tx_copy, rx, irq; u32 tx_pkts, rx_pkts, irqs; } bba_stats;
	extern int bba_fast;
	static u64 since;
	if (!bba_fast) { term_puts(c->t, "Only with the faster driver (config network.fast_driver on, then restart)\n"); return; }
	if (!since) since = gettime();
	if (c->argc > 1 && !strcmp(c->argv[1], "reset")) { memset(&bba_stats, 0, sizeof(bba_stats)); since = gettime(); term_puts(c->t, "reset\n"); return; }
	struct bba_stats st = bba_stats;
	u32 ms = diff_msec(since, gettime());
#define US(x) (u32)ticks_to_microsecs(x)
	term_printf(c->t, "over %u ms\nsent %u packets: waiting %u us, copying %u us\nreceived %u packets: %u us\ninterrupts %u: %u us (receiving included)\n",
	            ms, st.tx_pkts, US(st.tx_wait), US(st.tx_copy), st.rx_pkts, US(st.rx), st.irqs, US(st.irq));
#undef US
#else
	term_puts(c->t, "not in this build\n");
#endif
}

static void cmd_df(cmdctx *c)
{
	term_printf(c->t, "%-8s %10s %10s %10s\n", "card", "size MB", "used MB", "free MB");
	for (int i = 0; i < NDEV; i++) {
		if (!devices[i].mounted) continue;
		if (devices[i].kind == DEV_FLIPPY) { term_printf(c->t, "%-8s %10s %10s %10s  (the FlippyDrive does not report sizes)\n", devices[i].folder, "?", "?", "?"); continue; }
		if (devices[i].kind == DEV_DVD) { term_printf(c->t, "%-8s %10u %10u %10u  (read only)\n", devices[i].folder, (u32)(dvd_size >> 20), (u32)(dvd_size >> 20), 0u); continue; }
		struct statvfs st;
		char root[16];
		snprintf(root, sizeof(root), "%s:/", devices[i].name);
		ST_LOCK();
		int r = statvfs(root, &st);
		ST_UNLOCK();
		if (r) { term_printf(c->t, "%-8s  (no size information)\n", devices[i].folder); continue; }
		u64 total = (u64)st.f_blocks * st.f_frsize, freeb = (u64)st.f_bfree * st.f_frsize;
		term_printf(c->t, "%-10s %10llu %10llu %10llu\n", devices[i].folder, (unsigned long long)(total >> 20),
		            (unsigned long long)((total - freeb) >> 20), (unsigned long long)(freeb >> 20));
	}
}

typedef struct { const char *name, *usage, *what, *more; } helpentry;

static const helpentry helptab[] = {
	{ "ls",      "ls [-l] [path...]",           "list a folder",                 "-l shows date and size. Folders end in /. Also: ll, dir." },
	{ "cd",      "cd [path]",                   "change folder",                 "Without a path: back to /. .. goes up one folder." },
	{ "pwd",     "pwd",                         "show the current folder",       NULL },
	{ "echo",    "echo text",                   "print text",                    NULL },
	{ "mkdir",   "mkdir [-p] folder...",        "make a folder",                 "-p also makes missing folders on the way." },
	{ "touch",   "touch file...",               "make an empty file",            "Leaves existing files alone." },
	{ "cp",      "cp from... to",               "copy files or folders",         "Works between cards. Never overwrites: remove the target first. If 'to' is a folder, copies into it." },
	{ "mv",      "mv from... to",               "move or rename",                "Works between cards (copies, then deletes). Never overwrites." },
	{ "rm",      "rm [-r] path...",             "delete files",                  "-r deletes a folder with everything in it. A card itself cannot be deleted." },
	{ "rmdir",   "rmdir folder...",             "delete an empty folder",        NULL },
	{ "cat",     "cat file...",                 "print a text file",             "Ctrl-C stops it." },
	{ "head",    "head [-n N] file",            "first lines of a file",         "N lines, 10 if not given. Also after a |." },
	{ "grep",    "grep [-i -v -c -n] text [file...]", "lines that contain text",    "-i any case, -v lines without it, -c count, -n line numbers. Also after a |: ls | grep iso" },
	{ "wc",      "wc [file...]",                "count lines, words, bytes",     "Also after a |: ls | wc" },
	{ "sort",    "sort [-r] [file...]",         "sort lines",                    "-r reverse. Also after a |." },
	{ "tail",    "tail [-n N] file",            "last lines of a file",          "N lines, 10 if not given. Also after a |." },
	{ "hexdump", "hexdump [-s off] [-n len] file", "show bytes in hex",          "From offset off, len bytes (256 if not given). Also: xxd." },
	{ "vi",      "vi file",                     "edit a text file",              "i insert, Esc stop inserting, :w save, :q quit, :wq both, :q! quit without saving. "
	                                                                             "Also h j k l, w b, 0 $, gg G, x dd yy p u, /search n. Files up to 1 MB." },
	{ "md5sum",  "md5sum file...",              "MD5 checksum",                  "For checking game dumps against redump.org. Ctrl-C stops it." },
	{ "crc32",   "crc32 file...",               "CRC32 checksum",                "For checking game dumps against redump.org." },
	{ "netstat", "netstat [reset]",             "time spent in the network driver", "Only with fast_driver = on in config.ini: packets sent and received and the time in each part of the driver since the last reset." },
	{ "df",      "df",                          "free space per card",           "The FlippyDrive card cannot report its size." },
	{ "cards",   "cards",                       "what is in each card slot",     "Size, partitions and file system, also for cards that do not mount." },
	{ "rescan",  "rescan",                      "look for new cards",            "Cards put in after the start show up after this (or within a few seconds)." },
	{ "format",  "format slot slot",            "format an SD card (FAT32)",     "Erases the whole card! Type the slot twice: format sd-slot-b sd-slot-b. Cards: sd-slot-a, sd-slot-b, sd2sp2, gcloader, mmce-a, mmce-b, mmce-sp2. "
	                                                                             "The FlippyDrive card and the card gcremote was started from are refused." },
	{ "info",    "info",                        "version, address, cards",       NULL },
	{ "wget",    "wget [-q] [-O file] url",     "download from the internet",    "http and https (certificates checked; more authorities in .gcremote/cacert.pem). Saves in the current folder." },
	{ "zip",     "zip [-r] archive.zip file...", "make a zip file",               "-r includes folders with everything in them. Compressed (deflate); every unzip tool reads it." },
	{ "unzip",   "unzip file.zip [-d folder]",  "unpack a zip file",             "Into the current folder, or the -d folder. Names that would leave the folder are skipped." },
	{ "git",     "git clone|pull ...",          "fetch a GitHub repository",     "git clone https://github.com/owner/repo [folder] [-b branch or tag] fetches the files (no history). "
	                                                                             "git pull [folder] fetches them again. Only fetching: no commits or pushing." },
	{ "backup",  "backup [now]",                "backups on a PC or NAS",        "Every save backup is also copied to the share in config.ini ([backup] target, user, password). "
	                                                                             "Copies that fail are tried again every 10 minutes; backup now tries straight away." },
	{ "update",  "update [install [-f]]",       "update gcremote from GitHub",   "update shows the newest release; update install downloads it, checks its checksum, starts it, and "
	                                                                             "replaces the old file once the new one has run for a minute. The old file stays until then." },
	{ "bench",   "bench file [MB]",             "card read speed",               "Reads the file (or its first MB megabytes) from the card only, no network, and shows the speed." },
	{ "screenshot", "screenshot",               "save the TV picture as a PNG",  "640x480, in screenshots/ on the card gcremote was started from." },
	{ "gbp",     "gbp",                         "Game Boy Player status",        "Checks whether a Game Boy Player is attached and what is in its slot. Only reads; switches nothing on." },
	{ "log",     "log [lines]",                 "recent activity",               "The same as the list on the TV." },
	{ "date",    "date [sync | set YYYY-MM-DD HH:MM | zone [+1 [eu|none]]]", "show or set the clock",
	                                                                             "The clock is set from the internet when gcremote starts. date sync asks again, date set sets it by hand. "
	                                                                             "date zone shows or sets the timezone: hours (or minutes) from UTC, and eu for EU summer time. Default: +1 eu (Netherlands). "
	                                                                             "It is saved in the GameCube's own clock too, so Swiss shows it." },
	{ "hostname","hostname [name]",             "show or set the console's name", "Windows finds the console by this name: \\\\gamecube, ping gamecube, ssh gc@gamecube. Letters, digits and -, 15 at most." },
	{ "uptime",  "uptime",                      "time since gcremote started",   NULL },
	{ "run",     "run file.dol",                "start a program",               "Stops gcremote and starts the .dol from a card." },
	{ "reboot",  "reboot",                      "reset the console",             NULL },
	{ "stop",    "stop",                        "quit gcremote, back to the loader", "Same as START on the controller. gcremote stops answering." },
	{ "passwd",  "passwd",                      "set or remove the password",    "One password for FTP, telnet, SSH, SFTP and SMB. Enter twice. Empty (just Enter twice) removes it." },
	{ "config",  "config [section.key [value]]", "show or change a setting",     "Without arguments: the whole config.ini. With section.key: one setting. With a value: saves it; "
	                                                                             "restart to use it. Example: config smb.enabled off. Also the settings menu on the TV (Y)." },
	{ "restart", "restart",                     "start gcremote again",          "Needed after changing settings." },
	{ "clear",   "clear",                       "clear the screen",              NULL },
	{ "help",    "help [command]",              "this list, or help for one",    "Also: command --help." },
	{ "man",     "man command",                 "manual page of a command",      "Opens the full manual page. Space or f: next page, b: back, arrows or j k: one line, g G: start, end, /text: search, n: next match, q: quit." },
	{ "exit",    "exit",                        "close this session only",       "gcremote keeps running. Also Ctrl-D on an empty line. To quit gcremote itself: stop." },
};
#define NHELP ((int)(sizeof(helptab) / sizeof(helptab[0])))

static const char *help_alias(const char *n)
{
	static const char *pairs[][2] = { {"ll","ls"},{"dir","ls"},{"md","mkdir"},{"copy","cp"},{"move","mv"},{"ren","mv"},
		{"del","rm"},{"xxd","hexdump"},{"md5","md5sum"},{"vim","vi"},{"edit","vi"},{"cls","clear"},{"logout","exit"},{"quit","exit"},{"?","help"} };
	for (unsigned i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) if (!strcmp(n, pairs[i][0])) return pairs[i][1];
	return n;
}

static int help_one(term *t, const char *name)
{
	name = help_alias(name);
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
	{ "ls", "-l\tlong format: date, size (or <dir>) and name.\n-a\talso show hidden names (those starting with a dot, like .gcremote).", "ls\nls -l /sd-slot-b/GBA\\ ROM\nll /flippy/Games", "cd, df" },
	{ "cd", NULL, "cd /sd-slot-b\ncd ..\ncd \"GBA ROM\"", "pwd, ls" },
	{ "mkdir", "-p\tmake parent folders as needed; no error if the folder exists.", "mkdir -p /sd-slot-b/saves/gba", "rmdir, rm" },
	{ "cp", NULL, "cp game.iso /sd-slot-b/\ncp -r /flippy/Apps /sd-slot-b/Apps-copy\ncp /disc/*.iso /sd2sp2/", "mv, rm" },
	{ "mv", NULL, "mv old.txt new.txt\nmv /sd-slot-b/game.iso /flippy/Games/", "cp, rm" },
	{ "rm", "-r\tremove folders and everything in them.\n-f\taccepted and ignored.", "rm old.sav\nrm -r /sd-slot-b/test", "rmdir, mv" },
	{ "head", "-n N\tshow N lines (default 10). -N works too.", "head -n 20 swiss.ini", "tail, cat" },
	{ "tail", "-n N\tshow N lines (default 10). -N works too.", "tail -n 5 log.txt", "head, cat" },
	{ "hexdump", "-s off\tstart at byte off (decimal, or 0x... for hex).\n-n len\tshow len bytes (default 256).", "hexdump game.iso\nhexdump -s 0x20 -n 64 game.iso", "md5sum" },
	{ "vi", NULL, "vi /sd-slot-b/swiss.ini", "cat" },
	{ "md5sum", NULL, "md5sum /flippy/Games/*.iso\nmd5sum game.iso", "crc32" },
	{ "crc32", NULL, "crc32 game.iso", "md5sum" },
	{ "format", NULL, "format sd-slot-b sd-slot-b", "df, cards" },
	{ "log", NULL, "log\nlog 100", "info" },
	{ "run", NULL, "run /flippy/Apps/gcremote.dol", "reboot, stop" },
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
		const char *name = help_alias(c->argv[a]);
		if (!strcmp(c->argv[a], "man")) name = "man";
		const helpentry *h = NULL;
		for (int i = 0; i < NHELP; i++) if (!strcmp(helptab[i].name, name)) h = &helptab[i];
		if (!h) { term_err(c->t, "No manual entry for %s\n", c->argv[a]); continue; }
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
		if (!help_one(c->t, c->argv[1])) term_err(c->t, "No help for %s. Type help for the list.\n", c->argv[1]);
		return;
	}
	/* one command per line, so it fits a phone screen */
	for (int i = 0; i < NHELP; i++) term_printf(c->t, "%-8s %s\n", helptab[i].name, helptab[i].what);
	term_puts(c->t, "man command: the full manual. Cards: ls / shows them (flippy, sd-slot-a, memcard-a, disc...). Tab completes names.\n");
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
static void cmd_screenshot(term *t);

/* reads a file from its card only, to compare card speeds and settings */
static void cmd_bench(cmdctx *c)
{
	char path[PATH_MAX_LEN];
	vfile vf;
	if (c->argc < 2) { term_err(c->t, "%s", "usage: bench file [MB]\n"); return; }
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
	else term_printf(c->t, "%llu KB in %u ms: %u KB/s\n", (unsigned long long)(off >> 10), ms, ms ? (u32)(off * 1000 / 1024 / ms) : 0);
}
static void cmd_wget(cmdctx *c);
static void cmd_update(cmdctx *c);
static void update_ask(term *t);
static void cmd_unzip(cmdctx *c);
static void cmd_zip(cmdctx *c);
static void cmd_git(cmdctx *c);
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
	if (strpbrk(val, ";\r\n") || conf_set(sec, key, val)) { term_err(t, "%s", "Could not save the setting.\n"); return; }
	term_printf(t, "%s.%s = %s. Saved; type restart to use it.\n", sec, key, val);
	say("Setting %s.%s changed\n", sec, key);
}

#define PIPE_MAX (1024 * 1024)

/* "a | b | c": the output of each command is the input of the next (head, tail, grep, wc, sort, cat) */
static int shell_run_pipe(term *t, char *seg)
{
	char *stage[8];
	int n = 0, quote = 0;
	stage[n++] = seg;
	for (char *p = seg; *p && n < 8; p++) {
		if (*p == '"') quote = !quote;
		else if (*p == '\\' && p[1]) p++;
		else if (!quote && *p == '|') { *p = 0; stage[n++] = p + 1; }
	}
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
		end = shell_run_one(t, stage[i]);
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
		if (!strcmp(o, "-n") && strcmp(cmd, "grep") && i + 1 < c->argc) nlines = atoi(c->argv[++i]);
		else if (isdigit((unsigned char)o[1])) nlines = atoi(o + 1);
		else for (const char *q = o + 1; *q; q++) {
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

/* Runs a command line: commands separated by ; run one after another, && only while they work.
 * (Commands report failures on screen; && stops after a command printed an error line.) */
static int shell_run(term *t, char *line)
{
	char *p = line;
	int skip = 0;                                  /* after a failed command joined by &&: skip until the next ; */
	while (*p) {
		char *seg = p;
		int quote = 0, andand = 0;
		while (*p) {
			if (*p == '"') quote = !quote;
			else if (*p == '\\' && p[1]) { p += 2; continue; }
			else if (!quote && *p == ';') { *p++ = 0; break; }
			else if (!quote && *p == '&' && p[1] == '&') { *p = 0; p += 2; andand = 1; break; }
			p++;
		}
		if (!skip) {
			t->failed = 0;
			if (shell_run_pipe(t, seg)) return 1;
			if (andand && t->failed) skip = 1;
		} else if (!andand) skip = 0;                /* this skipped command ended at a ; */
	}
	return 0;
}

/* Runs one command. Returns 1 when the shell should end. */
static int shell_run_one(term *t, char *line)
{
	char *argv[40];
	int argc = split_words(line, argv, 40);
	if (!argc) return 0;
	cmdctx c = { t, t->s, argc, argv };
	const char *cmd = argv[0];
	session *s = t->s;

	/* "command --help" or "command -h": help for that command, whatever it is */
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
			if (!help_one(t, cmd)) term_err(t, "%s: unknown command (try help)\n", cmd);
			return 0;
		}
	}
	if (!strcmp(cmd, "exit") || !strcmp(cmd, "logout") || !strcmp(cmd, "quit")) return 1;
	else if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) cmd_help(&c);
	else if (!strcmp(cmd, "man")) cmd_man(&c);
	else if (!strcmp(cmd, "ls") || !strcmp(cmd, "dir")) cmd_ls(&c);
	else if (!strcmp(cmd, "ll")) { argv[argc++] = "-l"; c.argc = argc; cmd_ls(&c); }
	else if (!strcmp(cmd, "cd")) cmd_cd(&c);
	else if (!strcmp(cmd, "pwd")) term_printf(t, "%s\n", s->cwd);
	else if (!strcmp(cmd, "echo")) { for (int i = 1; i < argc; i++) term_printf(t, "%s%s", argv[i], i + 1 < argc ? " " : ""); term_puts(t, "\n"); }
	else if (!strcmp(cmd, "cat") && argc == 1 && t->pin) term_write(t, t->pin, t->pinlen);
	else if (!strcmp(cmd, "cat")) { for (int i = 1; i < argc; i++) show_file(&c, argv[i], 0, 0, 0, 0); }
	else if (!strcmp(cmd, "grep") || !strcmp(cmd, "wc") || !strcmp(cmd, "sort") || ((!strcmp(cmd, "head") || !strcmp(cmd, "tail")) && t->pin)) cmd_text(&c);
	else if (!strcmp(cmd, "head") || !strcmp(cmd, "tail")) {
		u32 n = 10;
		int i = 1;
		if (i + 1 < argc && !strcmp(argv[i], "-n")) { n = atoi(argv[i + 1]); i += 2; }
		else if (i < argc && argv[i][0] == '-' && isdigit((unsigned char)argv[i][1])) { n = atoi(argv[i] + 1); i++; }
		if (i >= argc) term_err(t, "usage: %s [-n lines] file\n", cmd);
		for (; i < argc; i++) show_file(&c, argv[i], cmd[0] == 'h' ? 1 : 2, n ? n : 10, 0, 0);
	}
	else if (!strcmp(cmd, "hexdump") || !strcmp(cmd, "xxd")) {
		u32 off = 0, len = 256;
		int i = 1;
		while (i + 1 < argc && argv[i][0] == '-') {
			if (!strcmp(argv[i], "-s")) off = strtoul(argv[i + 1], NULL, 0);
			else if (!strcmp(argv[i], "-n")) len = strtoul(argv[i + 1], NULL, 0);
			i += 2;
		}
		if (i >= argc) term_err(t, "%s", "usage: hexdump [-s offset] [-n length] file   (default: first 256 bytes)\n");
		else show_file(&c, argv[i], 3, 0, off, len);
	}
	else if (!strcmp(cmd, "md5sum") || !strcmp(cmd, "md5")) { if (argc < 2) term_err(t, "%s", "usage: md5sum file...\n"); cmd_sum(&c, 1); }
	else if (!strcmp(cmd, "crc32")) { if (argc < 2) term_err(t, "%s", "usage: crc32 file...\n"); cmd_sum(&c, 0); }
	else if (!strcmp(cmd, "cp") || !strcmp(cmd, "copy")) cmd_cpmv(&c, 0);
	else if (!strcmp(cmd, "mv") || !strcmp(cmd, "move") || !strcmp(cmd, "ren")) cmd_cpmv(&c, 1);
	else if (!strcmp(cmd, "rm") || !strcmp(cmd, "del")) cmd_rm(&c, 0);
	else if (!strcmp(cmd, "rmdir")) cmd_rm(&c, 1);
	else if (!strcmp(cmd, "mkdir") || !strcmp(cmd, "md")) cmd_mkdir(&c);
	else if (!strcmp(cmd, "touch")) cmd_touch(&c);
	else if (!strcmp(cmd, "vi") || !strcmp(cmd, "vim") || !strcmp(cmd, "edit")) {
		if (argc != 2) term_err(t, "%s", "usage: vi file\n");
		else { char path[PATH_MAX_LEN]; if (!resolve(&c, argv[1], path)) vi_edit(t, path); }
	}
	else if (!strcmp(cmd, "df")) cmd_df(&c);
	else if (!strcmp(cmd, "cards")) site_cards(s);
	else if (!strcmp(cmd, "rescan")) { v_rescan(); site_info(s); }
	else if (!strcmp(cmd, "info")) site_info(s);
	else if (!strcmp(cmd, "log")) cmd_log(&c);
	else if (!strcmp(cmd, "format")) {
		char arg[64] = "";
		for (int i = 1; i < argc; i++) { if (i > 1) strcat(arg, " "); strncat(arg, argv[i], 20); }
		site_format(s, arg);
	}
	else if (!strcmp(cmd, "run")) { if (argc != 2) term_err(t, "%s", "usage: run file.dol\n"); else site_run(s, argv[1]); }
	else if (!strcmp(cmd, "reboot")) { if (request_action(ACT_REBOOT, NULL, 0, NULL)) term_puts(t, "Resetting the console.\n"); }
	else if (!strcmp(cmd, "stop")) { if (request_action(ACT_EXIT, NULL, 0, NULL)) term_puts(t, "Leaving gcremote.\n"); }
	else if (!strcmp(cmd, "netstat")) cmd_netstat(&c);
	else if (!strcmp(cmd, "uptime")) term_printf(t, "up %u min %u s\n", now_ms() / 60000, now_ms() / 1000 % 60);
	else if (!strcmp(cmd, "date")) cmd_date(t, argc, argv);
	else if (!strcmp(cmd, "hostname")) cmd_hostname(t, argc, argv);
	else if (!strcmp(cmd, "gbp")) cmd_gbp(t, argc, argv);
	else if (!strcmp(cmd, "screenshot")) cmd_screenshot(t);
	else if (!strcmp(cmd, "bench")) cmd_bench(&c);
	else if (!strcmp(cmd, "wget")) cmd_wget(&c);
	else if (!strcmp(cmd, "update")) cmd_update(&c);
	else if (!strcmp(cmd, "unzip")) cmd_unzip(&c);
	else if (!strcmp(cmd, "zip")) cmd_zip(&c);
	else if (!strcmp(cmd, "git")) cmd_git(&c);
	else if (!strcmp(cmd, "backup")) cmd_backup(&c);
	else if (!strcmp(cmd, "clear") || !strcmp(cmd, "cls")) term_puts(t, "\x1b[2J\x1b[H");
	else if (!strcmp(cmd, "passwd")) cmd_passwd(t);
	else if (!strcmp(cmd, "config")) cmd_config(t, argc, argv);
	else if (!strcmp(cmd, "restart")) {
		const char *why = restart_self(s->fi);
		if (why) term_err(t, "restart: %s\n", why);
		else term_puts(t, "Restarting gcremote.\n");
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
			if (ch == ' ') add[n++] = '\\';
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

/* ---------- connections ---------- */

static int tn_rawrecv(term *t, u8 *buf, int n, int ms)
{
	fd_set rf;
	FD_ZERO(&rf);
	FD_SET(t->sock, &rf);
	struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
	if (net_select(t->sock + 1, &rf, NULL, NULL, ms < 0 ? NULL : &tv) <= 0) return 0;
	int r = net_recv(t->sock, buf, n, 0);
	return r > 0 ? r : -1;
}

static int tn_rawsend(term *t, const void *buf, int n)
{
	return send_all(t->sock, buf, n);
}

static void shell_loop(term *t);

static void shell_session(session *s)
{
	term *t = calloc(1, sizeof(term));
	if (!t) return;
	t->s = s;
	t->sock = s->ctrl;
	t->cols = 80;
	t->rows = 24;
	t->telnet = 1;
	t->crlf = 1;
	t->rawrecv = tn_rawrecv;
	t->rawsend = tn_rawsend;
	s->t = t;
	static const u8 nego[] = { IAC, WILL, OPT_ECHO, IAC, WILL, OPT_SGA, IAC, DO, OPT_NAWS };
	term_write(t, nego, sizeof(nego));
	term_poll(t, 300);                               /* let the client answer, so its window size is known */
	for (int tries = 0; ssh_password[0]; tries++) {
		char pw[64];
		int n = 0;
		if (tries == 3) { term_puts(t, "Wrong password.\n"); s->t = NULL; free(t); return; }
		term_puts(t, "Password: ");
		for (;;) {
			int k = term_key(t);
			if (k < 0 || k == 3) { s->t = NULL; free(t); return; }
			if (k == '\r' || k == '\n') break;
			if ((k == 127 || k == 8) && n) n--;
			else if (k >= 32 && k < 127 && n < 62) pw[n++] = k;
		}
		pw[n] = 0;
		term_puts(t, "\n");
		if (!strcmp(pw, ssh_password)) break;
		say("[%d] telnet wrong password from %s\n", s->id, s->peer);
	}
	shell_loop(t);
	s->t = NULL;
	free(t);
}

static void shell_loop(term *t)
{
	session *s = t->s;
	term_printf(t, "gcremote " BUILD " shell on GameCube %s. Type help for commands.\n", localip);
	update_ask(t);
	char line[LINE_MAX_LEN], prompt[PATH_MAX_LEN + 64];
	for (;;) {
		snprintf(prompt, sizeof(prompt), "\x1b[36;1mgc\x1b[37m:\x1b[33;1m%s\x1b[37;0m$ ", s->cwd);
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

static void *shell_thread(void *arg)
{
	session *s = arg;
	for (;;) {
		LWP_SemWait(s->wake);
		say("[%d] shell from %s\n", s->id, s->peer);
		shell_session(s);
		close_gently(s->ctrl);
		say("[%d] shell closed\n", s->id);
		LWP_MutexLock(sess_lock);
		s->active = 0;
		LWP_MutexUnlock(sess_lock);
	}
	return NULL;
}

static void *shell_accept_thread(void *arg)
{
	s32 lsock = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
	struct sockaddr_in a;
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons(SHELL_PORT);
	a.sin_addr.s_addr = INADDR_ANY;
	if (lsock < 0 || net_bind(lsock, (struct sockaddr *)&a, sizeof(a)) || net_listen(lsock, 2)) {
		say("Could not listen on port %d\n", SHELL_PORT);
		return NULL;
	}
	for (;;) {
		struct sockaddr_in c;
		u32 clen = sizeof(c);
		s32 cs = net_accept(lsock, (struct sockaddr *)&c, &clen);
		if (cs < 0) continue;
		if (quitting) { net_close(cs); continue; }
		session *slot = NULL;
		/* busy: the previous session may just be closing, so wait up to 5 s */
		for (int wait = 0; wait < 50 && !slot && !quitting; wait++) {
			LWP_MutexLock(sess_lock);
			for (int i = 0; i < MAX_SHELLS && !slot; i++) if (!shells[i].active) slot = &shells[i];
			if (!slot) { LWP_MutexUnlock(sess_lock); usleep(100 * 1000); }
		}
		if (!slot) LWP_MutexLock(sess_lock);
		if (slot) {
			slot->ctrl = cs;
			slot->pasv = -1;
			slot->kick = 0;
			slot->in_cmd = 0;
			slot->rnfr[0] = slot->cpfr[0] = 0;
			strcpy(slot->cwd, "/");
			inet_ntoa_r(c.sin_addr, slot->peer, sizeof(slot->peer));
			slot->last_cmd = now_ms();
			slot->active = 1;
		}
		LWP_MutexUnlock(sess_lock);
		if (slot) LWP_SemPost(slot->wake);
		else {
			static const char full[] = "The shell is in use by someone else.\r\n";
			send_all(cs, full, sizeof(full) - 1);
			net_close(cs);
		}
	}
	return NULL;
}

static void shell_start(void)
{
	for (int i = 0; i < MAX_SHELLS; i++) {
		session *s = &shells[i];
		s->id = MAX_SESSIONS + 1 + i;
		s->pasv = -1;
		s->buf = memalign(32, IO_SIZE);
		s->fi = memalign(32, sizeof(flippyfileinfo));
		s->fi2 = memalign(32, sizeof(flippyfileinfo));
		LWP_SemInit(&s->wake, 0, 1);
		start_thread(&s->thread, shell_thread, s, 128 * 1024, "a shell worker");
	}
	lwp_t th;
	start_thread(&th, shell_accept_thread, NULL, 32 * 1024, "the shell listener");
}
