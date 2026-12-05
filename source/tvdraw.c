/* tvdraw.c - the TV text drawer: geometry of the picture, the glyph scaler and the colour codes of the row text.
   Pure C (no libogc), so every mode is checked on Linux. See local/PLAN-crt-video.md, sections 2, 3 and 6. */
#include <stdio.h>
#include <string.h>
#include "tvdraw.h"
#include "tvfont.h"
#include "theme.h"

/* BT.601 limited range RGB to a packed YCbCr pixel pair, rounded at compile time. */
#define TV_Y(r,g,b) ((16000000u + 256788u*(r) + 504129u*(g) + 97906u*(b) + 500000u) / 1000000u)
#define TV_CB(r,g,b) ((128000000u + 439216u*(b) - 148223u*(r) - 290993u*(g) + 500000u) / 1000000u)
#define TV_CR(r,g,b) ((128000000u + 439216u*(r) - 367788u*(g) - 71427u*(b) + 500000u) / 1000000u)
#define TV_RGB(rgb) TV_RGB_(rgb)
#define TV_RGB_(r,g,b) ((TV_Y(r,g,b) << 24) | (TV_CB(r,g,b) << 16) | (TV_Y(r,g,b) << 8) | TV_CR(r,g,b))

/* The console colours of libogc2, with the hero mint in the bright green slot. Bright red (errors) is lighter than
 * the console's: the framebuffer keeps one colour per pixel pair, so thin strokes need their contrast in brightness. */
const unsigned tv_colour[20] = {
	0x10801080, 0x316D31B8, 0x515B5151, 0x71487189, 0x1DB81D77, 0x3DA53DAF, 0x5D935D48, 0xB580B580,
	0x7E807E80, TV_RGB_(255, 90, 90), TV_RGB(THEME_MINT), 0xD210D292, 0x29F0296E, 0x6ACA6ADE, 0xAAA6AA10, 0xEB80EB80,
	TV_RGB(THEME_TITLE), /* 16 title bar */
	TV_RGB(THEME_BAR),   /* 17 key legend and Activity bar */
	0xBC80BC80,    /* 18 light grey (200,200,200): the update notice */
	0x7A437ABF,    /* 19 orange (224,96,0): warnings */
};

#define BLACK 0x10801080u

/* ---- geometry (3) ---- */

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void tv_geometry(const tv_video *v, tv_geom *g)
{
	memset(g, 0, sizeof(*g));
	if (v->fb_width <= 0) return;                               /* strange mode: nothing is drawn */
	g->stride = ((v->fb_width + 15) & ~15) * 2;
	g->width = clampi(v->fb_width & ~1, 2, 720);
	g->height = clampi(v->xfb_height, 1, 576);
	int big = v->xfb_height >= 400;
	int vi_h = v->vi_height > 0 ? v->vi_height : (big ? g->height : 2 * g->height);
	vi_h = clampi(vi_h, 1, 576);
	int scan = v->tvmode & 3;                                   /* VI_INTERLACE 0, VI_NON_INTERLACE 1, VI_PROGRESSIVE 2, VI_3D 3 */
	if (2 * g->height <= vi_h) { g->cw = 16; g->ch = 12; }      /* DOUBLED: 240p, 288p, 264p */
	else if (scan == 0)        { g->cw = 16; g->ch = 24; }      /* INTERLACED */
	else                       { g->cw = 8;  g->ch = 12; }      /* PROGRESSIVE */
	/* auto (TV_MARGIN_AUTO): 1 percent in the progressive modes (480p, 576p), 5 percent in the interlaced and the 240p / 288p modes; a number 0..15 is used in every mode */
	int margin = v->margin < 0 ? (g->cw == 8 ? 1 : 5) : clampi(v->margin, 0, 15);
	g->margin = margin;
	g->sx = g->cw / 8;
	g->mx = ((g->width * margin + 99) / 100 + 1) & ~1;
	g->my = (g->height * margin + 99) / 100;
	if (big) g->my = (g->my + 1) & ~1;
	g->cols = clampi((g->width - 2 * g->mx) / g->cw, 0, TV_MAX_COLS);
	g->rows = clampi((g->height - 2 * g->my) / g->ch, 0, TV_MAX_ROWS);
	g->x0 = ((g->width - g->cols * g->cw) / 2) & ~1;
	g->y0 = (g->height - g->rows * g->ch) / 2;
	if (big) g->y0 &= ~1;
}

/* ---- words ---- */

/* one 32 bit store: the same bytes on a big endian console and on a Linux host */
static void put32(unsigned char *p, unsigned w)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	*(unsigned *)(void *)p = w;
#else
	p[0] = (unsigned char)(w >> 24); p[1] = (unsigned char)(w >> 16); p[2] = (unsigned char)(w >> 8); p[3] = (unsigned char)w;
#endif
}

/* bg + cov/2 * (fg - bg), cov in halves 0..2, rounded half up */
static unsigned blend(unsigned bg, unsigned fg, int cov) { return (bg * (unsigned)(2 - cov) + fg * (unsigned)cov + 1) >> 1; }

/* the word of two pixels with the coverages ca and cb (halves): luma of each pixel, chroma by the larger coverage */
static unsigned pair_word(unsigned fg, unsigned bg, int ca, int cb)
{
	unsigned fy = fg >> 24, by = bg >> 24;
	unsigned fcb = (fg >> 16) & 255, bcb = (bg >> 16) & 255, fcr = fg & 255, bcr = bg & 255;
	int cc = ca > cb ? ca : cb;
	return blend(by, fy, ca) << 24 | blend(bcb, fcb, cc) << 16 | blend(by, fy, cb) << 8 | blend(bcr, fcr, cc);
}

void tv_clear(unsigned char *fb, const tv_geom *g)
{
	for (int line = 0; line < g->height; line++)
		for (int x = 0; x < g->stride; x += 4) put32(fb + (size_t)line * g->stride + x, BLACK);
}

/* ---- glyphs and the cell line ---- */

static const unsigned char *glyph(unsigned char c)
{
	if (c == 1) return tv_tri_up;
	if (c == 2) return tv_tri_down;
	if (c < 32 || c > 126) c = '?';
	return tv_font[c - 32];
}

/* which font rows (and how much of each, in halves: they add up to 2) cell line y shows (2.2) */
static void line_rows(int ch, int y, int *r0, int *w0, int *r1, int *w1)
{
	if (ch % 8 == 0) { *r0 = y / (ch / 8); *w0 = 2; *r1 = *r0; *w1 = 0; return; }     /* 24: every font row on 3 lines */
	if (ch == 12) {                                                                    /* 12: area weighted, 1.5 lines per row */
		int g = 2 * (y / 3), k = y % 3;
		if (k == 0)      { *r0 = g; *w0 = 2; *r1 = g; *w1 = 0; }
		else if (k == 1) { *r0 = g; *w0 = 1; *r1 = g + 1; *w1 = 1; }
		else             { *r0 = g + 1; *w0 = 2; *r1 = g + 1; *w1 = 0; }
		return;
	}
	*r0 = y * 8 / ch; *w0 = 2; *r1 = *r0; *w1 = 0;                                     /* never used by a real mode */
}

/* the cw / 2 words of one cell on one cell line */
static void cell_words(unsigned *out, int cw, unsigned fg, unsigned bg, const unsigned char *gl, int r0, int w0, int r1, int w1)
{
	for (int p = 0; p < cw; p += 2) {
		int cov[2];
		for (int i = 0; i < 2; i++) {
			int gx = (p + i) * 8 / cw;
			cov[i] = w0 * ((gl[r0] >> gx) & 1) + w1 * ((gl[r1] >> gx) & 1);
		}
		out[p / 2] = pair_word(fg, bg, cov[0], cov[1]);
	}
}

/* ---- rows ---- */

typedef struct { unsigned char c; unsigned fg, bg; } tv_cell;

static unsigned fg_word(int fgi, int bright) { return tv_colour[(bright && fgi < 8) ? fgi + 8 : fgi]; }

/* the escape codes of 6 (only `m` acts) and the cells of one row; returns the number of cells (up to cols) */
static int parse_row(const char *text, int cols, tv_cell *cells)
{
	int fgi = 7, bgi = 0, bright = 0, n = 0;
	for (const unsigned char *p = (const unsigned char *)text; *p && n < cols;) {
		if (*p == 0x1b) {
			p++;
			if (*p != '[') continue;
			p++;
			int par[8], np = 0, cur = 0;
			while (*p && ((*p >= '0' && *p <= '9') || *p == ';')) {
				if (*p == ';') { if (np < 8) par[np++] = cur; cur = 0; }
				else { cur = cur * 10 + (*p - '0'); if (cur > 9999) cur = 9999; }
				p++;
			}
			if (np < 8) par[np++] = cur;
			if (!*p) break;
			if (*p++ != 'm') continue;
			for (int i = 0; i < np; i++) {
				int c = par[i];
				if (c == 0) { fgi = 7; bgi = 0; bright = 0; }
				else if (c == 1) bright = 1;
				else if (c >= 30 && c <= 37) { fgi = c - 30; bright = 0; }
				else if (c >= 40 && c <= 47) bgi = c - 40;
				else if (c >= 100 && c <= 107) bgi = c - 100 + 8;
				else if (c >= 108 && c <= 111) bgi = c - 108 + 16;
				else if (c == 112) fgi = 19;
			}
			continue;
		}
		cells[n].c = *p++; cells[n].fg = fg_word(fgi, bright); cells[n].bg = tv_colour[bgi]; n++;
	}
	int bgrest = bgi;
	for (int i = n; i < cols; i++) { cells[i].c = ' '; cells[i].fg = fg_word(fgi, bright); cells[i].bg = tv_colour[bgrest]; }
	return n;
}

void tv_draw_row(unsigned char *fb, const tv_geom *g, int row, const char *text)
{
	if (row < 0 || row >= g->rows || g->cols <= 0) return;
	tv_cell cells[TV_MAX_COLS];
	unsigned line[TV_MAX_COLS * 8];
	int wpc = g->cw / 2, last_key = -1;
	parse_row(text, g->cols, cells);
	for (int y = 0; y < g->ch; y++) {
		int r0, w0, r1, w1;
		line_rows(g->ch, y, &r0, &w0, &r1, &w1);
		int key = r0 | w0 << 4 | r1 << 8 | w1 << 12;
		if (key != last_key) {                                       /* identical lines are computed once */
			for (int c = 0; c < g->cols; c++)
				cell_words(line + c * wpc, g->cw, cells[c].fg, cells[c].bg, glyph(cells[c].c), r0, w0, r1, w1);
			last_key = key;
		}
		unsigned char *dst = fb + (size_t)(g->y0 + row * g->ch + y) * g->stride + (size_t)g->x0 * 2;
		for (int i = 0; i < g->cols * wpc; i++) put32(dst + 4 * i, line[i]);
	}
}

void tv_row_span(const tv_geom *g, int row, unsigned *offset, unsigned *bytes)
{
	if (row < 0 || row >= g->rows) { *offset = 0; *bytes = 0; return; }
	*offset = (unsigned)((g->y0 + row * g->ch) * g->stride);
	*bytes = (unsigned)(g->ch * g->stride);
}

void tv_text_at(unsigned char *fb, const tv_geom *g, int x, int y, const char *text, unsigned fg, unsigned bg)
{
	if (g->cw <= 0) return;
	int wpc = g->cw / 2;
	x &= ~1;
	for (const unsigned char *p = (const unsigned char *)text; *p; p++, x += g->cw) {
		if (x + g->cw <= 0) continue;
		if (x >= g->width) break;
		for (int yy = 0; yy < g->ch; yy++) {
			if (y + yy < 0 || y + yy >= g->height) continue;
			int r0, w0, r1, w1;
			unsigned w[8];
			line_rows(g->ch, yy, &r0, &w0, &r1, &w1);
			cell_words(w, g->cw, fg, bg, glyph(*p), r0, w0, r1, w1);
			for (int i = 0; i < wpc; i++) {
				int px = x + 2 * i;
				if (px >= 0 && px + 2 <= g->width) put32(fb + (size_t)(y + yy) * g->stride + (size_t)px * 2, w[i]);
			}
		}
	}
}

/* ---- the test picture (7.3): the whole TV raster, not the text box ---- */

/* a filled rectangle of one colour, clipped to the framebuffer; x and the width are rounded to pixel pairs */
static void fill(unsigned char *fb, const tv_geom *g, int x, int y, int w, int h, unsigned word)
{
	if (w <= 0 || h <= 0) return;
	int x1 = (x + w + 1) & ~1, y1 = y + h;
	x &= ~1;
	if (x < 0) x = 0;
	if (y < 0) y = 0;
	if (x1 > g->width) x1 = g->width;
	if (y1 > g->height) y1 = g->height;
	for (int line = y; line < y1; line++)
		for (int px = x; px < x1; px += 2) put32(fb + (size_t)line * g->stride + (size_t)px * 2, word);
}

typedef struct { const tv_video *v; const tv_geom *g; int b, bv, full_h, big, vi_w, vi_h; } testpic;

static int fx(const testpic *t, int s) { return (s - t->b) * t->g->width / t->vi_w; }
static int fy(const testpic *t, int l) { return (l - t->bv) * t->g->height / t->vi_h; }

/* lines are 2 pixels across and one line (small modes) or two lines (big modes) down, so nothing flickers */
static void vline(unsigned char *fb, const testpic *t, int x, int y0, int y1, unsigned word) { fill(fb, t->g, x, y0, 2, y1 - y0 + (t->big ? 2 : 1), word); }
static void hline(unsigned char *fb, const testpic *t, int y, int x0, int x1, unsigned word) { fill(fb, t->g, x0, y, x1 - x0 + 2, t->big ? 2 : 1, word); }
static void frame(unsigned char *fb, const testpic *t, int x0, int y0, int x1, int y1, unsigned word)
{
	vline(fb, t, x0, y0, y1, word); vline(fb, t, x1, y0, y1, word);
	hline(fb, t, y0, x0, x1, word); hline(fb, t, y1, x0, x1, word);
}

static void number(unsigned char *fb, const testpic *t, int x, int y, int n)
{
	char s[8];
	snprintf(s, sizeof(s), "%d", n);
	tv_text_at(fb, t->g, x, y, s, tv_colour[15], BLACK);
}

void tv_draw_test(unsigned char *fb, const tv_video *v, const tv_geom *g)
{
	tv_clear(fb, g);
	if (g->cw <= 0 || g->width <= 0) return;
	testpic t;
	int pal = (v->tvmode >> 2) == 1 || (v->tvmode >> 2) == 4;
	t.v = v; t.g = g; t.full_h = pal ? 576 : 480; t.big = v->xfb_height >= 400;
	t.vi_w = v->vi_width > 0 ? v->vi_width : g->width;
	t.vi_h = v->vi_height > 0 ? v->vi_height : (t.big ? g->height : 2 * g->height);
	t.b = (720 - t.vi_w) / 2; if (t.b < 0) t.b = 0;
	t.bv = (t.full_h - t.vi_h) / 2; if (t.bv < 0) t.bv = 0;
	/* 2. the grid: every 10 percent of the raster, dark grey */
	for (int p = 10; p <= 90; p += 10) {
		int x = fx(&t, 720 * p / 100), y = fy(&t, t.full_h * p / 100);
		vline(fb, &t, x, 0, g->height - 1, tv_colour[8]);
		hline(fb, &t, y, 0, g->width - 2, tv_colour[8]);
	}
	/* 3. frames: 93 percent cyan, 90 percent yellow, the text box green */
	{
		int sx = 720 * 35 / 1000, sy = t.full_h * 35 / 1000;
		frame(fb, &t, fx(&t, sx), fy(&t, sy), fx(&t, 720 - sx), fy(&t, t.full_h - sy), tv_colour[14]);
		sx = 720 * 5 / 100; sy = t.full_h * 5 / 100;
		frame(fb, &t, fx(&t, sx), fy(&t, sy), fx(&t, 720 - sx), fy(&t, t.full_h - sy), tv_colour[11]);
		if (g->cols > 0 && g->rows > 0) frame(fb, &t, g->x0, g->y0, g->x0 + g->cols * g->cw - 2, g->y0 + g->rows * g->ch - 1, tv_colour[10]);
	}
	/* 4. rulers through the middle, bright white: percent from every edge, numbers over the long ticks */
	{
		int ymid = g->height / 2, xmid = g->width / 2, lines = t.big ? 2 : 1;
		for (int side = 0; side < 2; side++) for (int p = 0; p <= 20; p++) {
			int lng = p % 5 == 0, sx = 720 * p / 100, sl = t.full_h * p / 100;
			int x = side ? fx(&t, 720 - sx) : fx(&t, sx), y = side ? fy(&t, t.full_h - sl) : fy(&t, sl);
			int th = lng ? g->ch : g->ch / 2, tw = lng ? g->cw : g->cw / 2;
			fill(fb, g, x, ymid - th / 2, 2, th, tv_colour[15]);                          /* left / right ruler: ticks across the line */
			fill(fb, g, xmid, y, tw, lines, tv_colour[15]);                               /* top / bottom ruler: ticks along the line */
			if (lng && p > 0) {
				int n = p > 9 ? 2 : 1;
				int tx = x - n * g->cw / 2;
				if (tx >= 0 && tx + n * g->cw <= g->width) number(fb, &t, tx, ymid - th / 2 - g->ch, p);
				number(fb, &t, xmid + tw + 2, y - g->ch / 2, p);
			}
		}
	}
	/* 5. corner markers: all four visible = the TV shows everything */
	fill(fb, g, 0, 0, g->cw, g->ch, tv_colour[9]);
	fill(fb, g, g->width - g->cw, 0, g->cw, g->ch, tv_colour[9]);
	fill(fb, g, 0, g->height - g->ch, g->cw, g->ch, tv_colour[9]);
	fill(fb, g, g->width - g->cw, g->height - g->ch, g->cw, g->ch, tv_colour[9]);
	/* 6. the text in the middle */
	{
		char line[24];
		if (v->margin < 0) snprintf(line, sizeof(line), "Margin: auto (%d%%)", g->margin);
		else snprintf(line, sizeof(line), "Margin: %d%%", g->margin);
		const char *text[5] = { "TEST PICTURE", line, "Left/Right/A: change", "X or B: back", "Green: the text area" };
		for (int i = 0; i < 5; i++) {
			int len = (int)strlen(text[i]);
			tv_text_at(fb, g, (g->width - len * g->cw) / 2, g->height / 2 - 3 * g->ch + i * g->ch, text[i], tv_colour[15], BLACK);
		}
	}
}
