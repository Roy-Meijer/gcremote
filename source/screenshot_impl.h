/*
 * screenshot_impl.h - the TV picture as a 640x480 PNG in /<start card>/screenshots,
 * included into main.c after shell_impl.h. The default PNG is stored uncompressed (deflate "stored"
 * blocks), which every viewer reads and needs no compressor here. SMALL and TINY (SITE SCREENSHOT SMALL, `screenshot small`) are for looking at the TV over a slow
 * connection: the same picture in at most 16 colours (a palette PNG, 4 bits a pixel, compressed with zlib), TINY also halved to 320x240; a text screen is a few KB.
 */
#include <zlib.h>

#define SHOT_W 640
#define SHOT_H 480

static u8 *shot_put32(u8 *p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; return p + 4; }

/* one chunk: length, type, data (already in place after the 8 header bytes), CRC */
static u8 *shot_chunk(u8 *p, const char *type, u32 len)
{
	shot_put32(p, len);
	memcpy(p + 4, type, 4);
	u32 crc = crc32_update(0, p + 4, len + 4);
	return shot_put32(p + 8 + len, crc);
}

/* rgb: SHOT_W * SHOT_H * 3 bytes; returns the PNG size, or 0 */
static u32 shot_png(const u8 *rgb, u8 *out)
{
	static const u8 sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
	u8 *p = out;
	memcpy(p, sig, 8);
	p += 8;
	u8 *d = p + 8;
	d = shot_put32(d, SHOT_W);
	d = shot_put32(d, SHOT_H);
	d[0] = 8; d[1] = 2; d[2] = 0; d[3] = 0; d[4] = 0;              /* 8 bits, RGB, no interlace */
	p = shot_chunk(p, "IHDR", 13);

	u32 row = 1 + SHOT_W * 3, raw = row * SHOT_H, nblk = (raw + 65534) / 65535;
	u32 zlen = 2 + raw + 5 * nblk + 4;
	d = p + 8;
	*d++ = 0x78; *d++ = 0x01;
	u32 a = 1, b = 0, left = raw, pos = 0;                          /* Adler-32 of the raw rows */
	while (left) {
		u32 n = left > 65535 ? 65535 : left;
		*d++ = left == n;                                           /* last block? stored */
		d[0] = n; d[1] = n >> 8; d[2] = ~n; d[3] = ~n >> 8;
		d += 4;
		for (u32 i = 0; i < n; i++, pos++) {
			u32 y = pos / row, x = pos % row;
			u8 v = x ? rgb[y * SHOT_W * 3 + x - 1] : 0;             /* filter byte 0, then the pixels */
			*d++ = v;
			a = (a + v) % 65521;
			b = (b + a) % 65521;
		}
		left -= n;
	}
	shot_put32(d, b << 16 | a);
	p = shot_chunk(p, "IDAT", zlen);
	p = shot_chunk(p, "IEND", 0);
	return p - out;
}

static u32 shot_size(void) { return 8 + 25 + 12 + 2 + (1 + SHOT_W * 3) * SHOT_H + 5 * (((1 + SHOT_W * 3) * SHOT_H + 65534) / 65535) + 4 + 12; }

/* the framebuffer (YUYV) scaled to 640x480 RGB */
static void shot_grab(u8 *rgb)
{
#ifdef GCREMOTE_HOST
	for (int y = 0; y < SHOT_H; y++)                              /* a test picture */
		for (int x = 0; x < SHOT_W; x++) {
			u8 *o = rgb + (y * SHOT_W + x) * 3;
			o[0] = x * 255 / SHOT_W; o[1] = y * 255 / SHOT_H; o[2] = (x / 80 + y / 60) & 1 ? 255 : 0;
		}
#else
	int fw = rmode->fbWidth, fh = rmode->xfbHeight;
	const u8 *fb = xfb;
	for (int y = 0; y < SHOT_H; y++) {
		const u8 *src = fb + (y * fh / SHOT_H) * fw * 2;
		for (int x = 0; x < SHOT_W; x++) {
			int sx = x * fw / SHOT_W;
			const u8 *q = src + (sx & ~1) * 2;                      /* Y0 U Y1 V */
			int Y = q[(sx & 1) ? 2 : 0], U = q[1] - 128, V = q[3] - 128;
			int r = Y + (1436 * V >> 10), g = Y - ((352 * U + 731 * V) >> 10), bl = Y + (1815 * U >> 10);
			u8 *o = rgb + (y * SHOT_W + x) * 3;
			o[0] = r < 0 ? 0 : r > 255 ? 255 : r;
			o[1] = g < 0 ? 0 : g > 255 ? 255 : g;
			o[2] = bl < 0 ? 0 : bl > 255 ? 255 : bl;
		}
	}
#endif
}

enum { SHOT_FULL, SHOT_SMALL, SHOT_TINY };

#ifdef GCREMOTE_HOST
/* a stand-in for a text screen: black, a navy and a blue bar, rows of white "letters", a few orange and red cells */
static void shot_fake_text(u8 *rgb)
{
	for (int y = 0; y < SHOT_H; y++) for (int x = 0; x < SHOT_W; x++) {
		u8 c[3] = { 0, 0, 0 };
		int row = y / 24, cell = x / 16, fx = x % 16, fy = y % 24;
		if (row == 0) { c[0] = 0; c[1] = 16; c[2] = 80; }
		else if (row == 1) { c[0] = 28; c[1] = 76; c[2] = 180; }
		if (row >= 2 && row < 19 && cell > 1 && cell < 38 && ((cell * 7 + row * 13) % 5) < 3 && fx > 2 && fx < 13 && fy > 4 && fy < 20 && ((fx + fy) & 1) == 0) { c[0] = c[1] = c[2] = 235; }
		if (row == 9 && cell == 1) { c[0] = 224; c[1] = 96; c[2] = 0; }
		if (row == 11 && cell < 2) { c[0] = 200; c[1] = 0; c[2] = 0; }
		memcpy(rgb + (y * SHOT_W + x) * 3, c, 3);
	}
}
#endif

/* The picture in at most 16 colours: the 15 colours that cover the most pixels (15 bit colour histogram) plus black, every pixel to the nearest of them. w, h: size of rgb. pal gets 16 RGB entries,
 * idx w * h bytes (0..15). The screen is a few flat colours and anti-aliased text, so this keeps it readable. Returns the number of colours used. */
static int shot_quantise(const u8 *rgb, int w, int h, u8 *idx, u8 pal[16][3])
{
	u32 *hist = calloc(32768, sizeof(u32));
	if (!hist) return 0;
	for (int i = 0; i < w * h; i++) hist[(rgb[i * 3] >> 3) << 10 | (rgb[i * 3 + 1] >> 3) << 5 | (rgb[i * 3 + 2] >> 3)]++;
	int n = 1;
	memset(pal, 0, 16 * 3);                                        /* entry 0 is black */
	for (; n < 16; n++) {
		u32 best = 0, bi = 0;
		for (u32 c = 1; c < 32768; c++) if (hist[c] > best) { best = hist[c]; bi = c; }
		if (!best) break;
		pal[n][0] = (bi >> 10) << 3 | 4; pal[n][1] = ((bi >> 5) & 31) << 3 | 4; pal[n][2] = (bi & 31) << 3 | 4;
		/* colours next to a chosen one are covered by it: they must not take the next entries */
		for (int r = -1; r <= 1; r++) for (int g = -1; g <= 1; g++) for (int b = -1; b <= 1; b++) {
			int rr = (int)(bi >> 10) + r, gg = (int)((bi >> 5) & 31) + g, bb = (int)(bi & 31) + b;
			if (rr >= 0 && rr < 32 && gg >= 0 && gg < 32 && bb >= 0 && bb < 32) hist[rr << 10 | gg << 5 | bb] = 0;
		}
	}
	free(hist);
	for (int i = 0; i < w * h; i++) {
		int bestd = 1 << 30, bj = 0;
		for (int j = 0; j < n; j++) {
			int dr = rgb[i * 3] - pal[j][0], dg = rgb[i * 3 + 1] - pal[j][1], db = rgb[i * 3 + 2] - pal[j][2];
			int d = dr * dr + dg * dg + db * db;
			if (d < bestd) { bestd = d; bj = j; }
		}
		idx[i] = (u8)bj;
	}
	return n;
}

/* a 4 bit palette PNG, deflate by zlib; returns the size (out must hold zlib's bound plus the chunks) or 0 */
static u32 shot_png_pal(const u8 *idx, int w, int h, u8 pal[16][3], int ncol, u8 *out, u32 cap)
{
	static const u8 sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
	u32 row = 1 + (w + 1) / 2, raw = row * h;
	u8 *tmp = malloc(raw);
	if (!tmp) return 0;
	for (int y = 0; y < h; y++) {
		u8 *r = tmp + (u32)y * row;
		r[0] = 0;
		for (int x = 0; x < w; x += 2) r[1 + x / 2] = (u8)(idx[y * w + x] << 4 | (x + 1 < w ? idx[y * w + x + 1] : 0));
	}
	u8 *p = out;
	memcpy(p, sig, 8);
	p += 8;
	u8 *d = p + 8;
	d = shot_put32(d, (u32)w);
	d = shot_put32(d, (u32)h);
	d[0] = 4; d[1] = 3; d[2] = 0; d[3] = 0; d[4] = 0;              /* 4 bits, palette, no interlace */
	p = shot_chunk(p, "IHDR", 13);
	d = p + 8;
	for (int i = 0; i < ncol; i++) { *d++ = pal[i][0]; *d++ = pal[i][1]; *d++ = pal[i][2]; }
	p = shot_chunk(p, "PLTE", (u32)ncol * 3);
	uLongf zl = compressBound(raw);
	if (zl + 8 + 12 + (p - out) + 12 + 12 > cap) { free(tmp); return 0; }
	if (compress2(p + 8, &zl, tmp, raw, 9) != Z_OK) { free(tmp); return 0; }
	free(tmp);
	p = shot_chunk(p, "IDAT", (u32)zl);
	p = shot_chunk(p, "IEND", 0);
	return (u32)(p - out);
}

/* saves a screenshot; 0 and the path in out, or an error text. mode: SHOT_FULL (640x480 RGB, stored), SHOT_SMALL (16 colours), SHOT_TINY (16 colours, 320x240) */
static const char *screenshot(char *out, int max, int mode)
{
	int home = home_dev();
	if (home < 0) return "no device to save it on";
	u8 *rgb = malloc(SHOT_W * SHOT_H * 3);
	u32 cap = (shot_size() + 31) & ~31;
	u8 *png = memalign(32, cap);
	if (!rgb || !png) { free(rgb); free(png); return "out of memory"; }
	shot_grab(rgb);
#ifdef GCREMOTE_HOST
	if (mode != SHOT_FULL) shot_fake_text(rgb);                     /* the host has no TV: the small pictures are tried on something that looks like a text screen */
#endif
	u32 n;
	if (mode == SHOT_FULL) n = shot_png(rgb, png);
	else {
		int w = SHOT_W, h = SHOT_H;
		if (mode == SHOT_TINY) {                                    /* 2 x 2 averaged into one pixel, in place (the destination never passes the source) */
			w = SHOT_W / 2; h = SHOT_H / 2;
			for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) for (int c = 0; c < 3; c++)
				rgb[(y * w + x) * 3 + c] = (u8)((rgb[((2 * y) * SHOT_W + 2 * x) * 3 + c] + rgb[((2 * y) * SHOT_W + 2 * x + 1) * 3 + c] + rgb[((2 * y + 1) * SHOT_W + 2 * x) * 3 + c] + rgb[((2 * y + 1) * SHOT_W + 2 * x + 1) * 3 + c] + 2) / 4);
		}
		u8 *idx = malloc((size_t)w * h);
		u8 pal[16][3];
		int ncol = idx ? shot_quantise(rgb, w, h, idx, pal) : 0;
		n = ncol ? shot_png_pal(idx, w, h, pal, ncol, png, cap) : 0;
		free(idx);
		if (!n) { free(rgb); free(png); return "could not make the small picture"; }
	}
	free(rgb);
	char dir[64];
	snprintf(dir, sizeof(dir), "/%s/screenshots", devices[home].folder);
	if (!v_isdir(dir)) v_mkdir(dir);
	time_t now = time(NULL);
	struct tm tmv;
	gmtime_r(&now, &tmv);
	snprintf(out, max, "%s/gcremote-%04d%02d%02d-%02d%02d%02d%s.png", dir, tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
	         tmv.tm_hour, tmv.tm_min, tmv.tm_sec, mode == SHOT_SMALL ? "-small" : mode == SHOT_TINY ? "-tiny" : "");
	static flippyfileinfo fi ATTRIBUTE_ALIGN(32);
	vfile vf;
	int r = v_open(out, &vf, &fi, 1, 0);
	if (r) { free(png); return "could not create the file"; }
	for (u32 off = 0; !r && off < n; off += IO_SIZE)
		r = v_write(&vf, png + off, n - off > IO_SIZE ? IO_SIZE : n - off, off);
	if (v_close(&vf)) r = 1;
	free(png);
	if (r) return "could not write the file";
	log_info(LS_SCREENSHOT, "%s", out);
	return NULL;
}

/* "" / "SMALL" / "TINY" (any case): the mode, or -1 */
static int shot_mode(const char *w)
{
	if (!w || !*w) return SHOT_FULL;
	if (!strcasecmp(w, "small")) return SHOT_SMALL;
	if (!strcasecmp(w, "tiny")) return SHOT_TINY;
	return -1;
}

static void cmd_screenshot(term *t, int argc, char **argv)
{
	char path[PATH_MAX_LEN];
	int mode = argc > 1 ? shot_mode(argv[1]) : SHOT_FULL;
	if (argc > 2 || mode < 0) { term_err(t, "usage: screenshot [small | tiny]\n"); return; }
	const char *why = screenshot(path, sizeof(path), mode);
	if (why) term_err(t, "screenshot: %s\n", why);
	else term_printf(t, "%s\n", path);
}
