/*
 * zip_impl.h - unzip and zip, included into main.c after https_impl.h.
 */
#include <zlib.h>

#define ZIP_IO (64 * 1024)

static u32 le16(const u8 *p) { return p[0] | p[1] << 8; }
static u32 le32(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }

/* mkdir -p for the folders above path (and path itself when dir is set) */
static int zip_mkdirs(const char *path, int dir)
{
	char p[PATH_MAX_LEN];
	snprintf(p, sizeof(p), "%s", path);
	for (char *q = strchr(p + 1, '/'); ; q = strchr(q + 1, '/')) {
		if (!q && !dir) break;
		if (q) *q = 0;
		if (strchr(p + 1, '/') && !v_isdir(p) && v_mkdir(p)) return -1;
		if (!q) break;
		*q = '/';
	}
	return 0;
}

/* a name from the archive, made safe; NULL to skip it */
static const char *zip_name(const char *name, int strip)
{
	for (int i = 0; i < strip; i++) {
		const char *sl = strchr(name, '/');
		if (!sl) return NULL;
		name = sl + 1;
	}
	if (!*name || *name == '/' || strchr(name, ':') || strchr(name, '\\')) return NULL;
	for (const char *p = name; (p = strstr(p, "..")); p += 2)
		if ((p == name || p[-1] == '/') && (!p[2] || p[2] == '/')) return NULL;
	return name;
}

/* extracts one entry; NULL when it worked */
static const char *zip_extract(vfile *in, u32 data, u32 csize, u32 usize, int method, u32 crc, const char *out, session *s)
{
	vfile o;
	u8 *obuf = memalign(32, ZIP_IO);
	if (!obuf) return "out of memory";
	if (v_open(out, &o, s->fi2, 1, 0)) { free(obuf); return "cannot create a file"; }
	z_stream zs;
	memset(&zs, 0, sizeof(zs));
	const char *err = NULL;
	if (method == 8 && inflateInit2(&zs, -MAX_WBITS) != Z_OK) err = "inflate failed";
	u32 inpos = 0, outpos = 0, sum = crc32(0, NULL, 0);
	int zr = Z_OK;
	while (!err && inpos < csize) {
		u32 n = csize - inpos > IO_SIZE ? IO_SIZE : csize - inpos;
		if (v_read(in, s->buf, n, data + inpos)) { err = "read error"; break; }
		inpos += n;
		if (method == 0) {
			sum = crc32(sum, s->buf, n);
			if (v_write(&o, s->buf, n, outpos)) err = "write error";
			outpos += n;
			continue;
		}
		zs.next_in = s->buf;
		zs.avail_in = n;
		while (!err && zs.avail_in && zr != Z_STREAM_END) {
			zs.next_out = obuf;
			zs.avail_out = ZIP_IO;
			zr = inflate(&zs, Z_NO_FLUSH);
			if (zr != Z_OK && zr != Z_STREAM_END && zr != Z_BUF_ERROR) { err = "damaged data"; break; }
			u32 got = ZIP_IO - zs.avail_out;
			sum = crc32(sum, obuf, got);
			if (got && v_write(&o, obuf, got, outpos)) err = "write error";
			outpos += got;
		}
	}
	if (method == 8) inflateEnd(&zs);
	if (!err && (outpos != usize || sum != crc)) err = "checksum does not match";
	if (err && buffered_card_upload(&o)) o.virtual_failed = 1;          /* a save is only written whole */
	if (v_close(&o) && !err) err = "write error";
	free(obuf);
	if (err) drop_failed_output(out);
	return err;
}

/* extracts a zip into dest, dropping the first strip folders of each name */
static const char *unzip_to(term *t, session *s, const char *zip, const char *dest, int strip, int *files, int *skipped)
{
	static char why[160];
	vfile in;
	*files = *skipped = 0;
	if (v_open(zip, &in, s->fi, 0, 0)) return "cannot open the zip file";
	u32 tail = in.size < 65558 ? (u32)in.size : 65558;
	u8 *tb = malloc(tail), *cd = NULL;
	const char *err = NULL;
	u32 cd_size = 0, cd_off = 0, count = 0;
	if (!tb || v_read(&in, tb, tail, (u32)(in.size - tail))) err = "cannot read the zip file";
	for (int i = (int)tail - 22; !err && i >= 0; i--)
		if (le32(tb + i) == 0x06054b50) { count = le16(tb + i + 10); cd_size = le32(tb + i + 12); cd_off = le32(tb + i + 16); break; }
	free(tb);
	if (!err && (!cd_size || (u64)cd_off + cd_size > in.size)) err = "not a zip file";
	if (!err && !(cd = malloc(cd_size))) err = "out of memory";
	if (!err && v_read(&in, cd, cd_size, cd_off)) err = "cannot read the zip file";
	u64 shown = gettime();
	for (u32 k = 0, p = 0; !err && k < count && p + 46 <= cd_size; k++) {
		const u8 *e = cd + p;
		if (le32(e) != 0x02014b50) { err = "damaged zip directory"; break; }
		u32 method = le16(e + 10), crc = le32(e + 16), csize = le32(e + 20), usize = le32(e + 24);
		u32 nlen = le16(e + 28), xlen = le16(e + 30), clen = le16(e + 32), lho = le32(e + 42);
		char raw[256];
		snprintf(raw, sizeof(raw), "%.*s", nlen < 255 ? (int)nlen : 255, (const char *)e + 46);
		p += 46 + nlen + xlen + clen;
		const char *name = zip_name(raw, strip);
		int top = strip && strchr(raw, '/') == raw + strlen(raw) - 1;        /* the archive's own top folder */
		if (!name) { if (!top) (*skipped)++; continue; }
		char out[PATH_MAX_LEN];
		if (snprintf(out, sizeof(out), "%s/%s", dest, name) >= (int)sizeof(out)) { (*skipped)++; continue; }
		int isdir = out[strlen(out) - 1] == '/';
		if (isdir) out[strlen(out) - 1] = 0;
		if (zip_mkdirs(out, isdir)) { snprintf(why, sizeof(why), "cannot make the folder for %s", name); err = why; break; }
		if (isdir) continue;
		if (method != 0 && method != 8) { (*skipped)++; continue; }
		u8 lh[30];
		if (v_read(&in, lh, 30, lho) || le32(lh) != 0x04034b50) { err = "damaged zip file"; break; }
		const char *x = zip_extract(&in, lho + 30 + le16(lh + 26) + le16(lh + 28), csize, usize, method, crc, out, s);
		if (x) { snprintf(why, sizeof(why), "%s: %s", name, x); err = why; break; }
		(*files)++;
		if (t->crlf && !t->cap && !t->output && diff_msec(shown, gettime()) > 2000) { term_printf(t, "\r%d file%s   ", *files, *files == 1 ? "" : "s"); shown = gettime(); }
		if (term_interrupted(t)) err = "stopped";
	}
	free(cd);
	v_close(&in);
	return err;
}

static void cmd_unzip(cmdctx *c)
{
	const char *zip = NULL, *dest = NULL;
	for (int i = 1; i < c->argc; i++) {
		if (!strcmp(c->argv[i], "-d") && i + 1 < c->argc) dest = c->argv[++i];
		else zip = c->argv[i];
	}
	if (!zip) { term_err(c->t, "%s", "usage: unzip file.zip [-d folder]\n"); return; }
	char zp[PATH_MAX_LEN], dp[PATH_MAX_LEN];
	if (resolve(c, zip, zp) || resolve(c, dest ? dest : ".", dp)) return;
	if (!v_isdir(dp) && (zip_mkdirs(dp, 1) || !v_isdir(dp))) { term_err(c->t, "unzip: cannot make %s\n", dp); return; }
	int files, skipped;
	const char *err = unzip_to(c->t, c->s, zp, dp, 0, &files, &skipped);
	if (c->t->crlf && !c->t->cap && !c->t->output) term_puts(c->t, "\r\x1b[K");
	if (err) term_err(c->t, "unzip: %s\n", err);
	else term_printf(c->t, "%d file%s into %s\n", files, files == 1 ? "" : "s", dp);
	if (!err && skipped) term_printf(c->t, "%d entr%s skipped (names outside the folder, or unsupported packing)\n", skipped, skipped == 1 ? "y" : "ies");
}

/* ---------- zip: make an archive (deflate, data descriptors, no zip64) ---------- */

typedef struct { char name[256]; u32 crc, csize, usize, off; int dir; } zip_ent;
typedef struct { vfile out; u32 pos; zip_ent *e; int n, cap; session *s; term *t; char self[PATH_MAX_LEN]; int bad; } zip_w;

static void zw_put(zip_w *z, const void *data, u32 n)
{
	if (z->bad || !n) return;
	if (v_write(&z->out, data, n, z->pos)) z->bad = 1;
	z->pos += n;
}

static void zw_hdr(u8 *h, u32 sig, int central, const zip_ent *e, int nlen)
{
	time_t now = time(NULL);
	struct tm tmv;
	gmtime_r(&now, &tmv);
	u32 dt = (tmv.tm_year - 80) << 25 | (tmv.tm_mon + 1) << 21 | tmv.tm_mday << 16 | tmv.tm_hour << 11 | tmv.tm_min << 5 | tmv.tm_sec / 2;
	u8 *p = h;
	#define P16(v) do { p[0] = (v); p[1] = (v) >> 8; p += 2; } while (0)
	#define P32(v) do { u32 _v = (v); p[0] = _v; p[1] = _v >> 8; p[2] = _v >> 16; p[3] = _v >> 24; p += 4; } while (0)
	P32(sig);
	if (central) P16(20);                               /* made by */
	P16(20); P16(e->dir ? 0 : 8); P16(e->dir ? 0 : 8);  /* version, flags (data descriptor), method */
	P32(dt);
	P32(central ? e->crc : 0); P32(central ? e->csize : 0); P32(central ? e->usize : 0);
	P16(nlen); P16(0);
	if (central) { P16(0); P16(0); P16(0); P32(e->dir ? 0x10 : 0); P32(e->off); }
	#undef P16
	#undef P32
}

static int zw_file(zip_w *z, const char *path, const char *name, int dir)
{
	if (!strcmp(path, z->self)) return 0;                 /* not the archive into itself */
	if (z->n == z->cap) {
		zip_ent *e = realloc(z->e, (z->cap = z->cap ? z->cap * 2 : 64) * sizeof(zip_ent));
		if (!e) return -1;
		z->e = e;
	}
	zip_ent *e = &z->e[z->n];
	memset(e, 0, sizeof(*e));
	snprintf(e->name, sizeof(e->name), "%s%s", name, dir ? "/" : "");
	e->dir = dir;
	e->off = z->pos;
	u8 h[46];
	int nlen = strlen(e->name);
	zw_hdr(h, 0x04034b50, 0, e, nlen);
	zw_put(z, h, 30);
	zw_put(z, e->name, nlen);
	if (!dir) {
		vfile in;
		if (v_open(path, &in, z->s->fi, 0, 0)) return -1;
		if (in.size > 0xFFFFFFF0u) { v_close(&in); return -1; }
		u8 *obuf = memalign(32, ZIP_IO);
		z_stream zs;
		memset(&zs, 0, sizeof(zs));
		int ok = obuf && deflateInit2(&zs, 6, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK;
		u32 crc = crc32(0, NULL, 0), off = 0;
		for (int flush = Z_NO_FLUSH; ok && flush != Z_FINISH; ) {
			u32 n = in.size - off > IO_SIZE ? IO_SIZE : (u32)(in.size - off);
			if (n && v_read(&in, z->s->buf, n, off)) { ok = 0; break; }
			crc = crc32(crc, z->s->buf, n);
			off += n;
			flush = off >= in.size ? Z_FINISH : Z_NO_FLUSH;
			zs.next_in = z->s->buf;
			zs.avail_in = n;
			do {
				zs.next_out = obuf;
				zs.avail_out = ZIP_IO;
				deflate(&zs, flush);
				zw_put(z, obuf, ZIP_IO - zs.avail_out);
			} while (zs.avail_out == 0);
		}
		e->crc = crc;
		e->usize = off;
		e->csize = ok ? zs.total_out : 0;
		if (obuf) deflateEnd(&zs);
		free(obuf);
		v_close(&in);
		if (!ok) return -1;
		u8 dd[16];
		u32 v[4] = { 0x08074b50, e->crc, e->csize, e->usize };
		for (int i = 0; i < 16; i++) dd[i] = v[i / 4] >> (8 * (i % 4));
		zw_put(z, dd, 16);
	}
	z->n++;
	return z->bad ? -1 : 0;
}

static int zw_tree(zip_w *z, const char *path, const char *name, int depth)
{
	if (!v_isdir(path)) return zw_file(z, path, name, 0);
	if (depth > 16 || zw_file(z, path, name, 1)) return -1;
	dirlist dl = { 0 };
	if (v_listdir(path, &dl)) { free(dl.e); return -1; }
	int r = 0;
	for (int i = 0; !r && i < dl.n; i++) {
		char cp[PATH_MAX_LEN], cn[256];
		if (snprintf(cp, sizeof(cp), "%s/%s", path, dl.e[i].name) >= (int)sizeof(cp) ||
		    snprintf(cn, sizeof(cn), "%s/%s", name, dl.e[i].name) >= (int)sizeof(cn)) { r = -1; break; }
		r = zw_tree(z, cp, cn, depth + 1);
		if (term_interrupted(z->t)) r = -1;
	}
	free(dl.e);
	return r;
}

static void cmd_zip(cmdctx *c)
{
	int recursive = 0, first = 0;
	for (int i = 1; i < c->argc; i++) {
		if (!strcmp(c->argv[i], "-r")) recursive = 1;
		else if (!first) first = i;
	}
	if (!first || first + 1 >= c->argc) { term_err(c->t, "%s", "usage: zip [-r] archive.zip file|folder...\n"); return; }
	zip_w z = { .s = c->s, .t = c->t };
	if (resolve(c, c->argv[first], z.self)) return;
	if (v_exists(z.self)) { term_err(c->t, "zip: %s exists already\n", z.self); return; }
	if (v_open(z.self, &z.out, c->s->fi2, 1, 0)) { term_err(c->t, "zip: cannot create %s\n", z.self); return; }
	int r = 0;
	for (int i = first + 1; !r && i < c->argc; i++) {
		if (!strcmp(c->argv[i], "-r")) continue;
		char p[PATH_MAX_LEN];
		if (resolve(c, c->argv[i], p)) { r = -1; break; }
		if (v_isdir(p) && !recursive) { term_err(c->t, "zip: %s is a folder (use -r)\n", c->argv[i]); continue; }
		r = zw_tree(&z, p, base_name(p), 0);
	}
	u32 cd = z.pos;
	for (int i = 0; !r && i < z.n; i++) {
		u8 h[46];
		int nlen = strlen(z.e[i].name);
		zw_hdr(h, 0x02014b50, 1, &z.e[i], nlen);
		zw_put(&z, h, 46);
		zw_put(&z, z.e[i].name, nlen);
	}
	u8 eocd[22] = { 0x50, 0x4b, 0x05, 0x06 };
	u32 cds = z.pos - cd;
	eocd[8] = eocd[10] = z.n; eocd[9] = eocd[11] = z.n >> 8;
	for (int i = 0; i < 4; i++) { eocd[12 + i] = cds >> (8 * i); eocd[16 + i] = cd >> (8 * i); }
	if (!r) zw_put(&z, eocd, 22);
	if (v_close(&z.out)) z.bad = 1;
	free(z.e);
	if (r || z.bad) { drop_failed_output(z.self); term_err(c->t, "%s", "zip: failed (a file could not be read, or the device is full)\n"); return; }
	{ char sz[24]; term_printf(c->t, "%s: %d entr%s, %s\n", z.self, z.n, z.n == 1 ? "y" : "ies", fmt_size(sz, z.pos)); }
}
