/*
 * sftp_impl.h - SFTP version 3 server for gcremote (included by ssh_impl.h).
 * Uses the same card layer as FTP and the shell: renames never overwrite,
 * folders are never replaced by files.
 */

#define SFTP_MAX_PACKET   (256 * 1024 + 64)
#define SFTP_MAX_HANDLES  8
#define SFTP_READ_MAX     (64 * 1024)
#define SFTP_RA_MAX       4                   /* reads ahead at once: each holds one of libogc2's 64 semaphores, which the network stack shares */

enum {
	SSH_FXP_INIT = 1, SSH_FXP_VERSION = 2, SSH_FXP_OPEN = 3, SSH_FXP_CLOSE = 4, SSH_FXP_READ = 5,
	SSH_FXP_WRITE = 6, SSH_FXP_LSTAT = 7, SSH_FXP_FSTAT = 8, SSH_FXP_SETSTAT = 9, SSH_FXP_FSETSTAT = 10,
	SSH_FXP_OPENDIR = 11, SSH_FXP_READDIR = 12, SSH_FXP_REMOVE = 13, SSH_FXP_MKDIR = 14, SSH_FXP_RMDIR = 15,
	SSH_FXP_REALPATH = 16, SSH_FXP_STAT = 17, SSH_FXP_RENAME = 18, SSH_FXP_READLINK = 19, SSH_FXP_SYMLINK = 20,
	SSH_FXP_STATUS = 101, SSH_FXP_HANDLE = 102, SSH_FXP_DATA = 103, SSH_FXP_NAME = 104, SSH_FXP_ATTRS = 105,
	SSH_FXP_EXTENDED = 200
};
enum { FX_OK = 0, FX_EOF = 1, FX_NO_SUCH_FILE = 2, FX_PERMISSION_DENIED = 3, FX_FAILURE = 4, FX_BAD_MESSAGE = 5, FX_OP_UNSUPPORTED = 8 };
enum { FXF_READ = 1, FXF_WRITE = 2, FXF_APPEND = 4, FXF_CREAT = 8, FXF_TRUNC = 0x10, FXF_EXCL = 0x20 };
enum { ATTR_SIZE = 1, ATTR_PERMISSIONS = 4, ATTR_ACMODTIME = 8 };

typedef struct {
	int used, isdir, write;
	int fresh;                   /* opened for writing from empty: if the session ends before the client closes it, it is deleted */
	int xfer;                    /* its slot in the transfer table (xfer_begin), file handles only */
	vfile vf;
	flippyfileinfo *fi;          /* 32-byte aligned, one per handle */
	char path[PATH_MAX_LEN];
	dirlist dl;
	int dirpos;
	aio_req ra;                  /* read-ahead: the block after the last read, read while that one is sent */
	u8 *ra_buf;                  /* 32-byte aligned, ra_cap bytes, kept between reads */
	u32 ra_cap, ra_off, ra_len;
	int ra_pending;
	u8 *wb;                      /* a write handle: requests that follow each other are gathered here and written as one block of IO_SIZE */
	u32 wb_off, wb_len;
	int wb_bad;                  /* a gathered block failed to write: the next request or the close says so */
} sftp_handle;

typedef struct {
	term *t;
	session *s;
	u8 *in, *out;
	u32 olen;
	sftp_handle h[SFTP_MAX_HANDLES];
} sftp_ctx;

/* ---------- packet building ---------- */

static void o_u8(sftp_ctx *c, u8 v) { if (c->olen < SFTP_MAX_PACKET) c->out[c->olen++] = v; }
static void o_u32(sftp_ctx *c, u32 v) { o_u8(c, v >> 24); o_u8(c, v >> 16); o_u8(c, v >> 8); o_u8(c, v); }
static void o_u64(sftp_ctx *c, u64 v) { o_u32(c, v >> 32); o_u32(c, (u32)v); }
static void o_bytes(sftp_ctx *c, const void *p, u32 n)
{
	o_u32(c, n);
	if (c->olen + n <= SFTP_MAX_PACKET) { memcpy(c->out + c->olen, p, n); c->olen += n; }
}
static void o_str(sftp_ctx *c, const char *s) { o_bytes(c, s, strlen(s)); }

static void o_begin(sftp_ctx *c, u8 type, u32 id)
{
	c->olen = 4;                                  /* length is filled in by o_send */
	o_u8(c, type);
	if (type != SSH_FXP_VERSION) o_u32(c, id);
}

static int o_send(sftp_ctx *c)
{
	u32 n = c->olen - 4;
	c->out[0] = n >> 24; c->out[1] = n >> 16; c->out[2] = n >> 8; c->out[3] = n;
	return c->t->rawsend(c->t, c->out, c->olen);
}

static int send_status(sftp_ctx *c, u32 id, u32 code, const char *msg)
{
	o_begin(c, SSH_FXP_STATUS, id);
	o_u32(c, code);
	o_str(c, msg);
	o_str(c, "en");
	return o_send(c);
}

/* attributes: size, permissions, times */
static void o_attrs(sftp_ctx *c, int isdir, u64 size, u32 mtime)
{
	o_u32(c, ATTR_SIZE | ATTR_PERMISSIONS | ATTR_ACMODTIME);
	o_u64(c, isdir ? 0 : size);
	o_u32(c, isdir ? 040755 : 0100644);
	o_u32(c, mtime);
	o_u32(c, mtime);
}

static u32 entry_mtime(const fentry *e)
{
	struct tm m = { 0 };
	m.tm_year = e->year - 1900;
	m.tm_mon = e->mon - 1;
	m.tm_mday = e->day;
	m.tm_hour = 12;
	time_t t = mktime(&m);
	return t > 0 ? (u32)t : 0;
}

/* ---------- packet reading ---------- */

typedef struct { const u8 *p; u32 left; int bad; } rd;

static u32 r_u32(rd *r)
{
	if (r->left < 4) { r->bad = 1; return 0; }
	u32 v = (u32)r->p[0] << 24 | r->p[1] << 16 | r->p[2] << 8 | r->p[3];
	r->p += 4; r->left -= 4;
	return v;
}
static u64 r_u64(rd *r) { u64 hi = r_u32(r); return hi << 32 | r_u32(r); }
static const u8 *r_bytes(rd *r, u32 *n)
{
	*n = r_u32(r);
	if (r->bad || *n > r->left) { r->bad = 1; *n = 0; return NULL; }
	const u8 *p = r->p;
	r->p += *n; r->left -= *n;
	return p;
}
/* a string into a C buffer; -1 if missing or too long */
static int r_str(rd *r, char *out, u32 max)
{
	u32 n;
	const u8 *p = r_bytes(r, &n);
	if (!p && r->bad) return -1;
	if (n >= max) { r->bad = 1; return -1; }
	memcpy(out, p, n);
	out[n] = 0;
	return 0;
}

/* SFTP path -> gcremote path; "." and "" mean the root */
static int sftp_path(rd *r, char *out)
{
	char raw[PATH_MAX_LEN * 2];
	if (r_str(r, raw, sizeof(raw))) return -1;
	return join_path("/", raw, out);
}

static sftp_handle *get_handle(sftp_ctx *c, rd *r)
{
	char hs[16];
	if (r_str(r, hs, sizeof(hs))) return NULL;
	if (hs[0] != 'h' || !isdigit((unsigned char)hs[1])) return NULL;
	int i = atoi(hs + 1);
	return i >= 0 && i < SFTP_MAX_HANDLES && c->h[i].used ? &c->h[i] : NULL;
}

static int new_handle(sftp_ctx *c)
{
	for (int i = 0; i < SFTP_MAX_HANDLES; i++) if (!c->h[i].used) return i;
	return -1;
}

static int send_handle(sftp_ctx *c, u32 id, int i)
{
	char hs[8];
	snprintf(hs, sizeof(hs), "h%d", i);
	o_begin(c, SSH_FXP_HANDLE, id);
	o_str(c, hs);
	return o_send(c);
}

static u32 fx_code(int r)
{
	if (r == FLIPPY_RESULT_NO_FILE || r == FLIPPY_RESULT_NO_PATH || r == 100 + ENOENT) return FX_NO_SUCH_FILE;
	if (r == FLIPPY_RESULT_DENIED || r == 100 + EACCES) return FX_PERMISSION_DENIED;
	return FX_FAILURE;
}

/* stat a path: 1 found (fills isdir, size, mtime), 0 not found */
static int sftp_lookup(const char *path, int *isdir, u64 *size, u32 *mtime)
{
	*mtime = 0;
	if (is_card_root(path)) { *isdir = 1; *size = 0; return 1; }
	if (v_isdir(path)) *isdir = 1, *size = 0;
	else {
		s64 sz = v_filesize(path);
		if (sz < 0) return 0;
		*isdir = 0;
		*size = sz;
	}
	/* the date comes from the folder listing */
	char parent[PATH_MAX_LEN];
	snprintf(parent, sizeof(parent), "%s", path);
	char *slash = strrchr(parent, '/');
	const char *name = slash ? slash + 1 : path;
	if (slash == parent) parent[1] = 0; else if (slash) *slash = 0;
	dirlist dl = {0};
	if (!v_listdir(parent, &dl))
		for (int i = 0; i < dl.n; i++) if (!strcmp(dl.e[i].name, name)) { *mtime = entry_mtime(&dl.e[i]); break; }
	free(dl.e);
	return 1;
}

/* a read ahead still running is waited for; the handle's file is only touched again after this */
static atomic_int sftp_ra_active;
static void ra_drop(sftp_handle *h)
{
	if (h->ra_pending) { aio_finish(&h->ra); atomic_fetch_sub(&sftp_ra_active, 1); }
	h->ra_pending = 0;
}

/* The Flippy and the cards write a block of IO_SIZE much faster than the 32 KB requests of most SFTP clients (0.14 against
 * 0.9 MiB/s on the FlippyDrive): the data of requests that follow each other is gathered and written at 64 KB. 0 or 1 (failed) */
static int wb_flush(sftp_handle *h)
{
	if (h->wb && h->wb_len) {
		if (v_write(&h->vf, h->wb, h->wb_len, h->wb_off)) h->wb_bad = 1;
		h->wb_off += h->wb_len;
		h->wb_len = 0;
	}
	return h->wb_bad;
}

static int close_handle(sftp_ctx *c, sftp_handle *h)
{
	int r = 0;
	ra_drop(h);
	free(h->ra_buf);
	h->ra_buf = NULL;
	if (!h->used) return 0;
	if (h->isdir) free(h->dl.e);
	else {
		if (wb_flush(h)) { h->vf.virtual_failed = 1; r = -1; }
		int cr = v_close(&h->vf);
		if (!r) r = cr;
		xfer_end(h->xfer);
	}
	free(h->wb);
	h->wb = NULL;
	if (h->write) { char sz[24]; log_c(c->s, "%s %s (%s)", LV_UPLOAD, h->path, fmt_size(sz, h->vf.size)); }
	free(h->fi);
	memset(h, 0, sizeof(*h));
	return r;
}

/* ---------- one request ---------- */

static int sftp_handle_packet(sftp_ctx *c, u8 type, rd *r)
{
	u32 id = type == SSH_FXP_INIT ? 0 : r_u32(r);
	c->s->last_cmd = now_ms();                   /* busy, as far as an automatic update goes */
	char path[PATH_MAX_LEN], path2[PATH_MAX_LEN];
	int isdir;
	u64 size;
	u32 mtime;

	switch (type) {
	case SSH_FXP_INIT:
		o_begin(c, SSH_FXP_VERSION, 0);
		o_u32(c, 3);
		return o_send(c);

	case SSH_FXP_REALPATH:
		if (sftp_path(r, path)) return send_status(c, id, FX_BAD_MESSAGE, "bad path");
		o_begin(c, SSH_FXP_NAME, id);
		o_u32(c, 1);
		o_str(c, path);
		o_str(c, path);
		o_u32(c, 0);                                 /* no attributes */
		return o_send(c);

	case SSH_FXP_STAT:
	case SSH_FXP_LSTAT:
		if (sftp_path(r, path)) return send_status(c, id, FX_BAD_MESSAGE, "bad path");
		if (!sftp_lookup(path, &isdir, &size, &mtime)) return send_status(c, id, FX_NO_SUCH_FILE, "no such file");
		o_begin(c, SSH_FXP_ATTRS, id);
		o_attrs(c, isdir, size, mtime);
		return o_send(c);

	case SSH_FXP_FSTAT: {
		sftp_handle *h = get_handle(c, r);
		if (!h) return send_status(c, id, FX_FAILURE, "bad handle");
		ra_drop(h);
		o_begin(c, SSH_FXP_ATTRS, id);
		o_attrs(c, h->isdir, h->vf.size, 0);
		return o_send(c);
	}

	case SSH_FXP_SETSTAT:
	case SSH_FXP_FSETSTAT:
		return send_status(c, id, FX_OK, "");        /* times and permissions are not kept: accept quietly */

	case SSH_FXP_OPENDIR: {
		if (sftp_path(r, path)) return send_status(c, id, FX_BAD_MESSAGE, "bad path");
		if (!v_isdir(path)) return send_status(c, id, FX_NO_SUCH_FILE, "no such folder");
		int i = new_handle(c);
		if (i < 0) return send_status(c, id, FX_FAILURE, "too many open handles");
		sftp_handle *h = &c->h[i];
		int lr = v_listdir(path, &h->dl);
		if (lr) { free(h->dl.e); memset(h, 0, sizeof(*h)); return send_status(c, id, lr < 0 ? FX_FAILURE : fx_code(lr), "cannot read folder"); }
		h->used = h->isdir = 1;
		snprintf(h->path, sizeof(h->path), "%s", path);
		return send_handle(c, id, i);
	}

	case SSH_FXP_READDIR: {
		sftp_handle *h = get_handle(c, r);
		if (!h || !h->isdir) return send_status(c, id, FX_FAILURE, "bad handle");
		if (h->dirpos >= h->dl.n) return send_status(c, id, FX_EOF, "");
		int count = h->dl.n - h->dirpos < 50 ? h->dl.n - h->dirpos : 50;
		o_begin(c, SSH_FXP_NAME, id);
		o_u32(c, count);
		for (int k = 0; k < count; k++) {
			fentry *e = &h->dl.e[h->dirpos++];
			char longname[PATH_MAX_LEN + 96];
			snprintf(longname, sizeof(longname), "%s 1 gc gc %10llu %s %2d %5d %s", e->isdir ? "drwxr-xr-x" : "-rw-r--r--",
			         e->isdir ? 0ULL : (unsigned long long)e->size, months[e->mon - 1], e->day, e->year, e->name);
			o_str(c, e->name);
			o_str(c, longname);
			o_attrs(c, e->isdir, e->size, entry_mtime(e));
		}
		return o_send(c);
	}

	case SSH_FXP_OPEN: {
		if (sftp_path(r, path)) return send_status(c, id, FX_BAD_MESSAGE, "bad path");
		u32 pflags = r_u32(r);
		if (r->bad) return send_status(c, id, FX_BAD_MESSAGE, "bad open");
		if (v_isdir(path)) return send_status(c, id, FX_FAILURE, "is a folder");
		int exists = v_exists(path);
		int write = (pflags & (FXF_WRITE | FXF_APPEND)) != 0;
		if (write) {
			if ((pflags & FXF_EXCL) && exists) return send_status(c, id, FX_FAILURE, "already exists");
			if (!(pflags & FXF_CREAT) && !exists) return send_status(c, id, FX_NO_SUCH_FILE, "no such file");
		} else if (!exists) return send_status(c, id, FX_NO_SUCH_FILE, "no such file");
		int i = new_handle(c);
		if (i < 0) return send_status(c, id, FX_FAILURE, "too many open handles");
		sftp_handle *h = &c->h[i];
		h->fi = memalign(32, sizeof(flippyfileinfo));
		if (!h->fi) return send_status(c, id, FX_FAILURE, "out of memory");
		int truncate = write && ((pflags & FXF_TRUNC) || !exists);
		int res = v_open(path, &h->vf, h->fi, write, truncate ? 0 : 1);   /* offset 0 = start empty */
		if (res) { char rb[200]; free(h->fi); h->fi = NULL; return send_status(c, id, res == GBA_RESULT_INUSE ? FX_FAILURE : fx_code(res), res == GBA_RESULT_INUSE ? refusal_text(rb, res) : "cannot open"); }
		h->used = 1;
		h->xfer = xfer_begin();                                     /* a file handle is a transfer until it is closed; a folder handle is not */
		h->write = write;
		h->fresh = truncate;
		snprintf(h->path, sizeof(h->path), "%s", path);
		
		return send_handle(c, id, i);
	}

	case SSH_FXP_CLOSE: {
		sftp_handle *h = get_handle(c, r);
		if (!h) return send_status(c, id, FX_FAILURE, "bad handle");
		int r = close_handle(c, h);
		if (r > 0) { char rb[200]; return send_status(c, id, FX_FAILURE, refusal_text(rb, r)); }
		return send_status(c, id, r ? FX_FAILURE : FX_OK, r ? "write error on the device" : "");
	}

	case SSH_FXP_READ: {
		sftp_handle *h = get_handle(c, r);
		u64 off = r_u64(r);
		u32 len = r_u32(r);
		if (!h || h->isdir || r->bad) return send_status(c, id, FX_FAILURE, "bad handle");
		if (h->write && wb_flush(h)) return send_status(c, id, FX_FAILURE, "write error on the device");   /* what was written is read back */
		if (off >= h->vf.size) return send_status(c, id, FX_EOF, "");
		if (off > 0xFFFFFFFFULL) return send_status(c, id, FX_FAILURE, "file too big: gcremote reads the first 4 GiB only");
		if (len > SFTP_READ_MAX) len = SFTP_READ_MAX;
		if (off + len > h->vf.size) len = (u32)(h->vf.size - off);
		o_begin(c, SSH_FXP_DATA, id);
		o_u32(c, len);
		if (c->olen + len > SFTP_MAX_PACKET) return send_status(c, id, FX_FAILURE, "too big");
		int have = 0;
		if (h->ra_pending && h->ra_off == (u32)off && h->ra_len == len) {   /* read ahead already */
			h->ra_pending = 0;
			int ra_bad = aio_finish(&h->ra);
			atomic_fetch_sub(&sftp_ra_active, 1);
			if (!ra_bad) { memcpy(c->out + c->olen, h->ra_buf, len); have = 1; }
		} else ra_drop(h);
		if (!have && v_read(&h->vf, c->out + c->olen, len, (u32)off)) return send_status(c, id, FX_FAILURE, "read error on the device");
		c->olen += len;
		u64 next = off + len, ra_len = next + len > h->vf.size ? h->vf.size - next : len;
		/* no read ahead on a cartridge (its reads are done by the caller, the answer would wait for two), nor on a file being written, nor past 4 GiB */
		if (!h->write && devices[h->vf.dev].kind != DEV_GBA && len && next < h->vf.size && next + ra_len <= 0x100000000ULL &&
		    atomic_load(&sftp_ra_active) < SFTP_RA_MAX) {
			if (h->ra_cap < len) {
				free(h->ra_buf);
				h->ra_buf = memalign(32, (len + 31) & ~31);
				h->ra_cap = h->ra_buf ? len : 0;
			}
			if (h->ra_buf) {
				h->ra_off = (u32)next;
				h->ra_len = (u32)ra_len;
				aio_start(&h->ra, &h->vf, h->ra_buf, h->ra_len, h->ra_off, 0);
				atomic_fetch_add(&sftp_ra_active, 1);
				h->ra_pending = 1;
			}
		}
		xfer_touch(h->xfer);
		return o_send(c);
	}

	case SSH_FXP_WRITE: {
		sftp_handle *h = get_handle(c, r);
		u64 off = r_u64(r);
		u32 len;
		const u8 *data = r_bytes(r, &len);
		if (!h || h->isdir || !h->write || r->bad) return send_status(c, id, FX_FAILURE, "bad handle");
		ra_drop(h);
		if (off > 0xFFFFFFFFULL || len > 0xFFFFFFFFULL - off) return send_status(c, id, FX_FAILURE, "file too big: gcremote writes up to 4 GiB");
		if (h->wb_bad) return send_status(c, id, FX_FAILURE, "write error on the device");
		if (!h->wb) h->wb = memalign(32, IO_SIZE);
		if (len && h->wb && len < IO_SIZE && !whole_save_upload(&h->vf)) {
			if (h->wb_len && (h->wb_off + h->wb_len != (u32)off || h->wb_len + len > IO_SIZE)) wb_flush(h);
			if (h->wb_bad) return send_status(c, id, FX_FAILURE, "write error on the device");
			if (!h->wb_len) h->wb_off = (u32)off;
			memcpy(h->wb + h->wb_len, data, len);
			h->wb_len += len;
			if (h->wb_len == IO_SIZE) wb_flush(h);
			if (h->wb_bad) return send_status(c, id, FX_FAILURE, "write error on the device");
		} else {
			if (wb_flush(h) || (len && v_write(&h->vf, data, len, (u32)off))) return send_status(c, id, FX_FAILURE, "write error on the device");
		}
		if (off + len > h->vf.size) h->vf.size = off + len;
		xfer_touch(h->xfer);
		return send_status(c, id, FX_OK, "");
	}

	case SSH_FXP_REMOVE:
	case SSH_FXP_RMDIR: {
		if (sftp_path(r, path)) return send_status(c, id, FX_BAD_MESSAGE, "bad path");
		if (is_card_root(path)) return send_status(c, id, FX_PERMISSION_DENIED, "a device cannot be removed");
		int d = v_isdir(path);
		if (type == SSH_FXP_REMOVE && d) return send_status(c, id, FX_FAILURE, "is a folder");
		if (type == SSH_FXP_RMDIR && !d) return send_status(c, id, v_exists(path) ? FX_FAILURE : FX_NO_SUCH_FILE, "not a folder");
		int res = v_delete(path);
		log_c_done(c->s, LV_DELETE, path, NULL, res);
		return send_status(c, id, res ? (d && res == FLIPPY_RESULT_DENIED ? FX_FAILURE : fx_code(res)) : FX_OK, res ? (d ? "folder not empty or not removable" : res == MC_RESULT_NO_BACKUP ? "no backup could be made, save kept" : "cannot remove") : "");
	}

	case SSH_FXP_MKDIR: {
		if (sftp_path(r, path)) return send_status(c, id, FX_BAD_MESSAGE, "bad path");
		int res = v_mkdir(path);
		log_c_done(c->s, LV_MKDIR, path, NULL, res);
		return send_status(c, id, res ? fx_code(res) : FX_OK, res ? "cannot make folder" : "");
	}

	case SSH_FXP_RENAME: {
		if (sftp_path(r, path) || sftp_path(r, path2)) return send_status(c, id, FX_BAD_MESSAGE, "bad path");
		int res = do_rename(c->s, path, path2);
		log_c_done(c->s, LV_RENAME, path, path2, res);
		return send_status(c, id, res ? fx_code(res) : FX_OK, res == FLIPPY_RESULT_EXIST ? "target exists" : res ? "cannot rename" : "");
	}

	case SSH_FXP_READLINK:
	case SSH_FXP_SYMLINK:
	case SSH_FXP_EXTENDED:
	default:
		return send_status(c, id, FX_OP_UNSUPPORTED, "not supported");
	}
}

static int sftp_recv_exact(term *t, u8 *buf, u32 n)
{
	while (n) {
		if (quitting || t->closed) return -1;
		int r = t->rawrecv(t, buf, n > 32768 ? 32768 : n, 1000);
		if (r < 0) return -1;
		if (r == 0) continue;
		buf += r;
		n -= r;
	}
	return 0;
}

static void sftp_serve(term *t)
{
	sftp_ctx *c = calloc(1, sizeof(sftp_ctx));
	if (!c) return;
	c->t = t;
	c->s = t->s;
	c->in = malloc(SFTP_MAX_PACKET);
	c->out = malloc(SFTP_MAX_PACKET);
	if (c->in && c->out) {
		u8 hdr[4];
		while (!sftp_recv_exact(t, hdr, 4)) {
			u32 len = (u32)hdr[0] << 24 | hdr[1] << 16 | hdr[2] << 8 | hdr[3];
			if (len < 1 || len > SFTP_MAX_PACKET) { char sz[24]; log_c(c->s, "packet of %s refused", fmt_size(sz, len)); break; }
			if (sftp_recv_exact(t, c->in, len)) break;
			rd r = { c->in + 1, len - 1, 0 };
			c->s->in_cmd = 1;
			int res = sftp_handle_packet(c, c->in[0], &r);
			c->s->in_cmd = 0;
			if (res < 0) break;
		}
	}
	for (int i = 0; i < SFTP_MAX_HANDLES; i++) {                /* the session ended with these still open: the uploads broke off */
		sftp_handle *h = &c->h[i];
		ra_drop(h);
		if (whole_save_upload(&h->vf)) h->vf.virtual_failed = 1;
		int drop = h->used && h->write && h->fresh && !buffered_card_upload(&h->vf) && leftover_deletable(h->path);
		char path[PATH_MAX_LEN];
		u64 size = h->vf.size;
		snprintf(path, sizeof(path), "%s", h->path);
		if (drop) h->write = 0;                                    /* no "upload" line for it */
		close_handle(c, h);
		if (drop) {
			char sz[24];
			int d = leftover_delete(path, (s64)size);
			log_c(c->s, "%s %s broken off after %s, %s", LV_UPLOAD, path, fmt_size(sz, size),
			      d == FLIPPY_RESULT_LOCKED ? "deleted when the FlippyDrive is free" : d ? "could not delete it" : "deleted");
		}
	}
	free(c->in);
	free(c->out);
	free(c);
}
