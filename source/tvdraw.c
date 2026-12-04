/* tvdraw.c - the TV text drawer: geometry of the picture, the glyph scaler and the colour codes of the row text.
   Pure C (no libogc), so every mode is checked on Linux. See local/PLAN-crt-video.md, sections 2, 3 and 6. */
#include <string.h>
#include "tvdraw.h"
#include "tvfont.h"

/* the 16 console colours of libogc2 (console.c color_table), then our four */
const unsigned tv_colour[20] = {
	0x10801080, 0x316D31B8, 0x515B5151, 0x71487189, 0x1DB81D77, 0x3DA53DAF, 0x5D935D48, 0xB580B580,
	0x7E807E80, 0x515A51F0, 0x91369122, 0xD210D292, 0x29F0296E, 0x6ACA6ADE, 0xAAA6AA10, 0xEB80EB80,
	0x209E2074,    /* 16 darkest navy (0,16,80): the title bar */
	0x4FB54F63,    /* 17 medium dark blue (28,76,180): key line and Activity bar */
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
	int margin = clampi(v->margin, 0, 15);
	if (2 * g->height <= vi_h) { g->cw = 16; g->ch = 12; }      /* DOUBLED: 240p, 288p, 264p */
	else if (scan == 0)        { g->cw = 16; g->ch = 24; }      /* INTERLACED */
	else                       { g->cw = 8;  g->ch = 12; }      /* PROGRESSIVE */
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

/* step 5 draws the real picture; until then it only clears */
void tv_draw_test(unsigned char *fb, const tv_video *v, const tv_geom *g)
{
	(void)v;
	tv_clear(fb, g);
}
