/*
 * scp_impl.h - the classic SCP protocol over an SSH exec channel, for scp clients that do not use SFTP
 * ("scp -O", and OpenSSH before 9.0). The client runs "scp -t <folder>" to send files and "scp -f <path>"
 * to fetch them; the files go through the same file layer as SFTP, so cards, memory cards and cartridges
 * keep their rules. Included from ssh_impl.h.
 *
 * Messages from the client: C<mode> <size> <name>\n then size bytes and a 0 byte; D<mode> 0 <name>\n opens a
 * folder, E\n closes it, T... a time stamp (ignored). Every message is answered with a 0 byte, or 1 and a text.
 */

#define SCP_DEPTH 16

typedef struct {
	term *t;
	u8 *buf;                         /* the session's IO buffer */
	char dir[SCP_DEPTH][PATH_MAX_LEN];
	int depth;
	int recursive;
} scp_ctx;

static int scp_byte(term *t)
{
	return term_getc(t, -1);
}

/* n bytes from the client; 0, or -1 when the connection is gone */
static int scp_read(term *t, u8 *dst, u32 n)
{
	while (n) {
		if (t->inpos >= t->inlen && term_poll(t, -1) <= 0) return -1;
		u32 k = (u32)(t->inlen - t->inpos);
		if (k > n) k = n;
		memcpy(dst, t->in + t->inpos, k);
		t->inpos += k;
		dst += k;
		n -= k;
	}
	return 0;
}

static int scp_line(term *t, char *out, int max)
{
	int n = 0, c;
	while ((c = scp_byte(t)) >= 0 && c != '\n') if (n < max - 1) out[n++] = c;
	out[n] = 0;
	return c < 0 ? -1 : 0;
}

static void scp_ok(term *t) { term_write(t, "\0", 1); }

static void scp_error(term *t, const char *msg)
{
	char b[200];
	int n = snprintf(b, sizeof(b), "\001scp: %s\n", msg);
	term_write(t, b, n);
}

/* the client's answer to what was sent: 0 fine, -1 an error text came (shown), connection gone */
static int scp_ack(term *t)
{
	int c = scp_byte(t);
	if (c == 0) return 0;
	if (c > 0) {
		char msg[200];
		scp_line(t, msg, sizeof(msg));
	}
	return -1;
}

/* a name with no path in it: FatFs also takes '\\' as a separator ("..\\x" would leave the folder), and control characters are never meant */
static int scp_name_ok(const char *n)
{
	if (!n[0] || !strcmp(n, ".") || !strcmp(n, "..")) return 0;
	for (; *n; n++) if (*n == '/' || *n == '\\' || (unsigned char)*n < 0x20 || *n == 0x7f) return 0;
	return 1;
}

#define SCP_MAX_FILE 0xFFFFFFFFULL           /* offsets are 32 bits all the way down to the card */

/* ---------- receiving: scp -t ---------- */

static int scp_receive_file(scp_ctx *c, const char *path, u64 size)
{
	term *t = c->t;
	vfile vf;
	int r = v_open(path, &vf, t->s->fi, 1, 0);
	if (r) { { char rb[200]; scp_error(t, r == GBA_RESULT_INUSE ? refusal_text(rb, r) : "cannot create that file"); }; return 1; }
	scp_ok(t);                                           /* the go-ahead only now that the file is open */
	int xf = xfer_begin();
	u64 off = 0;
	int bad = 0;
	u8 *b[2] = { c->buf, t->s->buf2 };                    /* with the second block: written while the next one arrives */
	aio_req rq;
	int cur = 0, pending = 0;
	while (off < size) {
		u32 n = size - off > IO_SIZE ? IO_SIZE : (u32)(size - off);
		if (scp_read(t, b[cur], n)) {                         /* the connection dropped: a save is not written from part of its data */
			if (pending) aio_finish(&rq);
			if (whole_save_upload(&vf)) vf.virtual_failed = 1;
			v_close(&vf);
			xfer_end(xf);
			if (leftover_deletable(path)) {                   /* nor is a half file kept under the name */
				char sz[24];
				int d = leftover_delete(path, bad ? -1 : (s64)off);
				log_c(t->s, "%s %s broken off after %s, %s", LV_UPLOAD, path, fmt_size(sz, off),
				      d == FLIPPY_RESULT_LOCKED ? "deleted when the FlippyDrive is free" : d ? "could not delete it" : "deleted");
			}
			return -1;
		}
		xfer_touch(xf);
		if (b[1]) {
			if (pending) { if (aio_finish(&rq)) bad = 1; pending = 0; }
			if (!bad) { aio_start(&rq, &vf, b[cur], n, (u32)off, 1); pending = 1; cur ^= 1; }
		} else if (!bad && v_write(&vf, b[cur], n, (u32)off)) bad = 1;
		off += n;
	}
	if (pending && aio_finish(&rq)) bad = 1;
	if (bad && whole_save_upload(&vf)) vf.virtual_failed = 1;
	r = v_close(&vf);
	xfer_end(xf);
	if (scp_byte(t) != 0) return -1;                     /* the 0 behind the data */
	if (bad || r < 0) { scp_error(t, "write error on the device"); return 1; }
	if (r > 0) { char rb[200]; scp_error(t, refusal_text(rb, r)); return 1; }
	{ char sz[24]; log_c(t->s, "%s %s (%s)", LV_UPLOAD, path, fmt_size(sz, size)); }
	return 0;
}

/* 0 when the client is done, -1 on a broken connection */
static int scp_sink(scp_ctx *c, const char *target, int must_be_dir)
{
	term *t = c->t;
	int target_dir = v_isdir(target);
	if (must_be_dir && !target_dir) { scp_error(t, "that is not a folder"); return -1; }
	snprintf(c->dir[0], PATH_MAX_LEN, "%s", target);
	c->depth = 0;
	scp_ok(t);
	for (;;) {
		int m = scp_byte(t);
		if (m < 0) return 0;                             /* the client closed: all sent */
		char line[PATH_MAX_LEN + 64];
		if (m == 'E') {
			scp_line(t, line, sizeof(line));
			if (c->depth) c->depth--;
			scp_ok(t);
			continue;
		}
		if (m != 'C' && m != 'D' && m != 'T') { scp_error(t, "unexpected message"); return -1; }
		if (scp_line(t, line, sizeof(line))) return -1;
		if (m == 'T') { scp_ok(t); continue; }
		unsigned mode;
		unsigned long long size;
		char name[256];
		if (sscanf(line, "%o %llu %255[^\n]", &mode, &size, name) != 3 || !scp_name_ok(name)) { scp_error(t, "bad file name"); return -1; }
		char path[PATH_MAX_LEN];
		int indir = c->depth > 0 || target_dir;
		if (indir) {
			if (snprintf(path, sizeof(path), "%s/%s", c->dir[c->depth], name) >= (int)sizeof(path)) { scp_error(t, "path too long"); return -1; }
		} else snprintf(path, sizeof(path), "%s", c->dir[0]);    /* one file to a new name */
		if (m == 'D') {
			if (c->depth + 1 >= SCP_DEPTH) { scp_error(t, "folders too deep"); return -1; }
			if (!v_isdir(path) && v_mkdir(path)) { scp_error(t, "cannot create that folder"); return -1; }
			snprintf(c->dir[++c->depth], PATH_MAX_LEN, "%s", path);
			scp_ok(t);
			continue;
		}
		if (v_isdir(path)) { scp_error(t, "is a folder"); return -1; }
		if (size > SCP_MAX_FILE) { scp_error(t, "file too big: 4 GiB is the most gcremote can take"); continue; }
		int r = scp_receive_file(c, path, size);
		if (r < 0) return -1;
		if (!r) scp_ok(t);
	}
}

/* ---------- sending: scp -f ---------- */

static int scp_send_path(scp_ctx *c, const char *path, const char *name, int top)
{
	term *t = c->t;
	char head[PATH_MAX_LEN + 64];
	if (v_isdir(path)) {
		if (!c->recursive) { scp_error(t, "not a regular file (use -r)"); return top ? -1 : 0; }
		if (c->depth >= SCP_DEPTH) { scp_error(t, "folders too deep"); return -1; }
		int n = snprintf(head, sizeof(head), "D0755 0 %s\n", name);
		term_write(t, head, n);
		if (scp_ack(t)) return -1;
		dirlist dl = {0};
		if (v_listdir(path, &dl) < 0) { scp_error(t, "cannot read that folder"); return -1; }
		int r = 0;
		c->depth++;
		for (int i = 0; i < dl.n && !r; i++) {
			char sub[PATH_MAX_LEN];
			if (!scp_name_ok(dl.e[i].name) || snprintf(sub, sizeof(sub), "%s%s%s", path, strcmp(path, "/") ? "/" : "", dl.e[i].name) >= (int)sizeof(sub)) continue;
			r = scp_send_path(c, sub, dl.e[i].name, 0);
		}
		c->depth--;
		free(dl.e);
		if (r) return r;
		term_write(t, "E\n", 2);
		return scp_ack(t);
	}
	vfile vf;
	if (!v_exists(path) || v_open(path, &vf, t->s->fi, 0, 0)) { scp_error(t, "no such file"); return top ? -1 : 0; }
	if (vf.size > SCP_MAX_FILE) { v_close(&vf); scp_error(t, "file too big: 4 GiB is the most gcremote can send"); return top ? -1 : 0; }
	int n = snprintf(head, sizeof(head), "C0644 %llu %s\n", (unsigned long long)vf.size, name);
	term_write(t, head, n);
	int r = scp_ack(t);
	int xf = xfer_begin();
	u8 *b[2] = { c->buf, t->s->buf2 };
	if (b[1]) {                                          /* the next block is read while this one is sent */
		aio_req rq;
		int cur = 0, pending = 0;
		u64 off = 0;
		u32 k = 0;
		if (!r && vf.size) {
			k = vf.size > IO_SIZE ? IO_SIZE : (u32)vf.size;
			aio_start(&rq, &vf, b[0], k, 0, 0);
			pending = 1;
		}
		while (pending && !t->closed) {
			pending = 0;
			if (aio_finish(&rq)) { r = -1; break; }
			u32 got = k;
			u64 next = off + got;
			if (next < vf.size) {
				k = vf.size - next > IO_SIZE ? IO_SIZE : (u32)(vf.size - next);
				aio_start(&rq, &vf, b[cur ^ 1], k, (u32)next, 0);
				pending = 1;
			}
			term_write(t, b[cur], got);
			xfer_touch(xf);
			off = next;
			cur ^= 1;
		}
		if (pending) aio_finish(&rq);
	} else
	for (u64 off = 0; !r && off < vf.size && !t->closed; ) {
		u32 k = vf.size - off > IO_SIZE ? IO_SIZE : (u32)(vf.size - off);
		if (v_read(&vf, c->buf, k, (u32)off)) { r = -1; break; }
		term_write(t, c->buf, k);
		xfer_touch(xf);
		off += k;
	}
	v_close(&vf);
	xfer_end(xf);
	if (r || t->closed) return -1;
	scp_ok(t);
	if (scp_ack(t)) return -1;
	{ char sz[24]; log_c(t->s, "%s %s (%s)", LV_DOWNLOAD, path, fmt_size(sz, vf.size)); }
	return 0;
}

/* "scp -t|-f [-r] [-d] [-p] [-v] [-q] <path>" as the client runs it */
static void scp_serve(term *t, const char *args)
{
	scp_ctx *c = calloc(1, sizeof(*c));
	if (!c) return;
	c->t = t;
	c->buf = t->s->buf;
	int sink = 0, source = 0, must_be_dir = 0;
	const char *p = args;
	for (;;) {
		while (*p == ' ') p++;
		if (p[0] != '-' || !p[1]) break;
		if (p[1] == '-' && (!p[2] || p[2] == ' ')) { p += 2; while (*p == ' ') p++; break; }
		for (p++; *p && *p != ' '; p++) {
			if (*p == 't') sink = 1;
			else if (*p == 'f') source = 1;
			else if (*p == 'r') c->recursive = 1;
			else if (*p == 'd') must_be_dir = 1;
		}
	}
	char raw[PATH_MAX_LEN * 2], path[PATH_MAX_LEN];
	int n = 0;
	for (; *p && n < (int)sizeof(raw) - 1; p++) {                 /* the path as the client quoted it for a shell */
		if (*p == '\\' && p[1]) p++;
		else if (*p == '\'' || *p == '"') continue;
		raw[n++] = *p;
	}
	raw[n] = 0;
	if ((sink == source) || join_path("/", raw, path)) { scp_error(t, "usage: scp -t|-f <path>"); free(c); return; }
	if (sink) scp_sink(c, path, must_be_dir);
	else if (scp_ack(t) == 0) {
		const char *name = strrchr(path, '/');
		name = name && name[1] ? name + 1 : "root";
		scp_send_path(c, path, name, 1);
	}
	free(c);
}
