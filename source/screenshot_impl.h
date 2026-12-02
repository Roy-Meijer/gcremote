/*
 * screenshot_impl.h - the TV picture as a 640x480 PNG in /<start card>/screenshots,
 * included into main.c after shell_impl.h. The PNG is stored uncompressed (deflate "stored"
 * blocks), which every viewer reads and needs no compressor here.
 */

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

/* saves a screenshot; 0 and the path in out, or an error text */
static const char *screenshot(char *out, int max)
{
	int home = home_dev();
	if (home < 0) return "no card to save it on";
	u8 *rgb = malloc(SHOT_W * SHOT_H * 3);
	u32 cap = (shot_size() + 31) & ~31;
	u8 *png = memalign(32, cap);
	if (!rgb || !png) { free(rgb); free(png); return "out of memory"; }
	shot_grab(rgb);
	u32 n = shot_png(rgb, png);
	free(rgb);
	char dir[64];
	snprintf(dir, sizeof(dir), "/%s/screenshots", devices[home].folder);
	if (!v_isdir(dir)) v_mkdir(dir);
	time_t now = time(NULL);
	struct tm tmv;
	gmtime_r(&now, &tmv);
	snprintf(out, max, "%s/gcremote-%04d%02d%02d-%02d%02d%02d.png", dir, tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
	         tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
	static flippyfileinfo fi ATTRIBUTE_ALIGN(32);
	vfile vf;
	int r = v_open(out, &vf, &fi, 1, 0);
	if (r) { free(png); return "could not create the file"; }
	for (u32 off = 0; !r && off < n; off += IO_SIZE)
		r = v_write(&vf, png + off, n - off > IO_SIZE ? IO_SIZE : n - off, off);
	if (v_close(&vf)) r = 1;
	free(png);
	if (r) return "could not write the file";
	say("Screenshot: %s\n", out);
	return NULL;
}

static void cmd_screenshot(term *t)
{
	char path[PATH_MAX_LEN];
	const char *why = screenshot(path, sizeof(path));
	if (why) term_err(t, "screenshot: %s\n", why);
	else term_printf(t, "%s\n", path);
}
