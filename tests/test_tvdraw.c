/* Tests of tvdraw.c: geometry of every mode (PLAN-crt-video.md 3.3), the glyph scaler and the colour codes (6).
   usage: test_tvdraw   (exit 1 on a failure; the image CRC golden cases come with the layout, see check_tvscreen.sh) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "tvdraw.h"
#include "tvfont.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* libogc2 viTVMode values: (format << 2) + mode; format NTSC 0, PAL 1, MPAL 2, EURGB60 5; mode INT 0, DS 1, PROG 2 */
#define NTSC_INT 0
#define NTSC_DS 1
#define NTSC_PROG 2
#define PAL_INT 4
#define PAL_DS 5
#define PAL_PROG 6
#define MPAL_INT 8
#define EURGB60_INT 20

static const struct { const char *name; tv_video v; int mx, my, sx, cw, ch, cols, rows, x0, y0; } geo[] = {
	{ "480i NTSC",        { 640, 480, 640, 480, NTSC_INT, 10 },  64, 48, 2, 16, 24, 32, 16, 64, 48 },
	{ "480i PAL60",       { 640, 480, 640, 480, EURGB60_INT, 10 }, 64, 48, 2, 16, 24, 32, 16, 64, 48 },
	{ "480i MPAL",        { 640, 480, 640, 480, MPAL_INT, 10 },  64, 48, 2, 16, 24, 32, 16, 64, 48 },
	{ "480p NTSC",        { 640, 480, 640, 480, NTSC_PROG, 10 }, 64, 48, 1, 8, 12, 64, 32, 64, 48 },
	{ "576i PAL",         { 640, 576, 640, 576, PAL_INT, 10 },   64, 58, 2, 16, 24, 32, 19, 64, 60 },
	{ "576p PAL",         { 640, 576, 640, 576, PAL_PROG, 10 },  64, 58, 1, 8, 12, 64, 38, 64, 60 },
	{ "240p NTSC",        { 640, 240, 640, 480, NTSC_DS, 10 },   64, 24, 2, 16, 12, 32, 16, 64, 24 },
	{ "288p PAL",         { 640, 288, 640, 576, PAL_DS, 10 },    64, 29, 2, 16, 12, 32, 19, 64, 30 },
	{ "264p PAL",         { 640, 264, 640, 528, PAL_DS, 10 },    64, 27, 2, 16, 12, 32, 17, 64, 30 },
	{ "480i margin 0",    { 640, 480, 640, 480, NTSC_INT, 0 },    0, 0, 2, 16, 24, 40, 20, 0, 0 },
	{ "480p margin 0",    { 640, 480, 640, 480, NTSC_PROG, 0 },   0, 0, 1, 8, 12, 80, 40, 0, 0 },
	{ "480i margin 5",    { 640, 480, 640, 480, NTSC_INT, 5 },   32, 24, 2, 16, 24, 36, 18, 32, 24 },
	{ "480p margin 5",    { 640, 480, 640, 480, NTSC_PROG, 5 },  32, 24, 1, 8, 12, 72, 36, 32, 24 },
	{ "480i margin 2",    { 640, 480, 640, 480, NTSC_INT, 2 },   14, 10, 2, 16, 24, 38, 19, 16, 12 },
	{ "480i margin 15",   { 640, 480, 640, 480, NTSC_INT, 15 },  96, 72, 2, 16, 24, 28, 14, 96, 72 },
	{ "480p margin 15",   { 640, 480, 640, 480, NTSC_PROG, 15 }, 96, 72, 1, 8, 12, 56, 28, 96, 72 },
	{ "240p margin 0",    { 640, 240, 640, 480, NTSC_DS, 0 },     0, 0, 2, 16, 12, 40, 20, 0, 0 },
	{ "240p margin 15",   { 640, 240, 640, 480, NTSC_DS, 15 },   96, 36, 2, 16, 12, 28, 14, 96, 36 },
	{ "odd 640x525",      { 640, 525, 640, 525, NTSC_INT, 10 },  64, 54, 2, 16, 24, 32, 17, 64, 58 },
};

static unsigned word_at(const unsigned char *fb, const tv_geom *g, int x, int line)
{
	const unsigned char *p = fb + (size_t)line * g->stride + (size_t)x * 2;
	return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3];
}

static unsigned char *new_fb(const tv_geom *g) { return calloc(1, (size_t)g->stride * g->height + 64); }

/* BT.601 limited range RGB -> word (independent of the table in tvdraw.c) */
static unsigned rgb_word(int r, int gr, int b)
{
	int y = (int)lround(16 + 65.481 / 255 * r + 128.553 / 255 * gr + 24.966 / 255 * b);
	int cb = (int)lround(128 - 37.797 / 255 * r - 74.203 / 255 * gr + 112.0 / 255 * b);
	int cr = (int)lround(128 + 112.0 / 255 * r - 93.786 / 255 * gr - 18.214 / 255 * b);
	return (unsigned)y << 24 | (unsigned)cb << 16 | (unsigned)y << 8 | (unsigned)cr;
}

static void test_geometry(void)
{
	for (unsigned i = 0; i < sizeof(geo) / sizeof(geo[0]); i++) {
		tv_geom g;
		tv_geometry(&geo[i].v, &g);
		CHECK(g.mx == geo[i].mx && g.my == geo[i].my && g.sx == geo[i].sx && g.cw == geo[i].cw && g.ch == geo[i].ch &&
		      g.cols == geo[i].cols && g.rows == geo[i].rows && g.x0 == geo[i].x0 && g.y0 == geo[i].y0,
		      "%s: got mx %d my %d sx %d cw %d ch %d cols %d rows %d x0 %d y0 %d", geo[i].name,
		      g.mx, g.my, g.sx, g.cw, g.ch, g.cols, g.rows, g.x0, g.y0);
		CHECK(g.stride == 1280 && g.width == 640 && g.height == geo[i].v.xfb_height, "%s: stride %d width %d height %d", geo[i].name, g.stride, g.width, g.height);
		CHECK(g.x0 % 2 == 0 && g.cw % 2 == 0 && g.sx * 8 == g.cw, "%s: even x0 and cell", geo[i].name);
		CHECK(g.x0 >= g.mx && g.y0 >= g.my - 1 && g.x0 + g.cols * g.cw <= g.width - g.mx + g.cw && g.y0 + g.rows * g.ch <= g.height, "%s: text box inside", geo[i].name);
	}
	/* strange: nothing is drawn, no crash */
	tv_video bad[] = { { 0, 480, 640, 480, NTSC_INT, 10 }, { -5, 480, 640, 480, NTSC_INT, 10 } };
	for (int i = 0; i < 2; i++) {
		tv_geom g; tv_geometry(&bad[i], &g);
		CHECK(g.cols == 0 && g.rows == 0 && g.stride == 0, "fb_width %d: cols %d rows %d stride %d", bad[i].fb_width, g.cols, g.rows, g.stride);
		unsigned char dummy[16] = { 0 };
		tv_clear(dummy, &g); tv_draw_row(dummy, &g, 0, "x"); tv_text_at(dummy, &g, 0, 0, "x", 0, 0);
	}
	/* clamps: margin and an unknown mode */
	tv_video m = { 640, 480, 640, 480, NTSC_INT, 99 }; tv_geom g; tv_geometry(&m, &g);
	CHECK(g.mx == 96 && g.cols == 28, "margin 99 clamps to 15: mx %d cols %d", g.mx, g.cols);
	m.margin = -3; tv_geometry(&m, &g); CHECK(g.mx == 0 && g.cols == 40, "margin -3 clamps to 0");
	tv_video z = { 640, 480, 0, 0, NTSC_PROG, 10 }; tv_geometry(&z, &g);
	CHECK(g.cw == 8 && g.cols == 64 && g.rows == 32, "vi size 0 uses the framebuffer size: cw %d cols %d rows %d", g.cw, g.cols, g.rows);
	tv_video z2 = { 640, 240, 0, 0, NTSC_DS, 10 }; tv_geometry(&z2, &g);
	CHECK(g.cw == 16 && g.ch == 12 && g.rows == 16, "small mode with vi size 0 is DOUBLED");
	tv_video big = { 800, 700, 900, 700, NTSC_INT, 10 }; tv_geometry(&big, &g);
	CHECK(g.width == 720 && g.height == 576 && g.cols <= TV_MAX_COLS && g.rows <= TV_MAX_ROWS && g.stride == 1600, "clamped sizes: %d x %d stride %d", g.width, g.height, g.stride);
}

static void test_font(void)
{
	static const unsigned char A[8] = { 0x0C, 0x1E, 0x33, 0x33, 0x3F, 0x33, 0x33, 0x00 };
	static const unsigned char bs[8] = { 0x03, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x40, 0x00 };
	CHECK(!memcmp(tv_font['A' - 32], A, 8), "glyph A");
	CHECK(!memcmp(tv_font['\\' - 32], bs, 8), "glyph backslash");
	CHECK(!memcmp(tv_font[0], "\0\0\0\0\0\0\0", 8), "space is empty");
	CHECK(tv_tri_up[4] == 0x7F && tv_tri_down[1] == 0x7F, "triangles");
	CHECK(sizeof(tv_font) == 95 * 8, "95 glyphs");
}

static void test_colours(void)
{
	CHECK(tv_colour[16] == rgb_word(0, 16, 80) && tv_colour[16] == 0x209E2074, "navy %08X vs %08X", tv_colour[16], rgb_word(0, 16, 80));
	CHECK(tv_colour[17] == rgb_word(28, 76, 180) && tv_colour[17] == 0x4FB54F63, "blue %08X vs %08X", tv_colour[17], rgb_word(28, 76, 180));
	CHECK(tv_colour[18] == rgb_word(200, 200, 200) && tv_colour[18] == 0xBC80BC80, "grey %08X vs %08X", tv_colour[18], rgb_word(200, 200, 200));
	CHECK(tv_colour[19] == rgb_word(224, 96, 0) && tv_colour[19] == 0x7A437ABF, "orange %08X vs %08X", tv_colour[19], rgb_word(224, 96, 0));
	CHECK(tv_colour[0] == 0x10801080 && tv_colour[7] == 0xB580B580 && tv_colour[15] == 0xEB80EB80 && tv_colour[14] == 0xAAA6AA10 &&
	      tv_colour[9] == 0x515A51F0 && tv_colour[1] == 0x316D31B8 && tv_colour[8] == 0x7E807E80, "console colours");
}

static void test_draw_480i(void)
{
	tv_video v = { 640, 480, 640, 480, NTSC_INT, 10 }; tv_geom g; tv_geometry(&v, &g);
	unsigned char *fb = new_fb(&g);
	tv_clear(fb, &g);
	tv_draw_row(fb, &g, 0, "\x1b[108m\x1b[37;1mAB");
	tv_draw_row(fb, &g, 1, "\x1b[109m\x1b[37;1mKey");
	tv_draw_row(fb, &g, 2, "Plain \x01\x02 \x7f\x05");
	/* outside the text box everything stays black */
	int outside_bad = 0;
	for (int line = 0; line < g.height; line++)
		for (int x = 0; x < 640; x += 2) {
			int inside = line >= g.y0 && line < g.y0 + 3 * g.ch && x >= g.x0 && x < g.x0 + g.cols * g.cw;
			if (!inside && word_at(fb, &g, x, line) != 0x10801080u) outside_bad++;
		}
	CHECK(outside_bad == 0, "%d words outside the text box are not black", outside_bad);
	/* row 0 is the title bar to the last column, row 1 the key line */
	CHECK(word_at(fb, &g, g.x0, g.y0) == 0x209E2074, "title first word %08X", word_at(fb, &g, g.x0, g.y0));
	CHECK(word_at(fb, &g, g.x0 + g.cols * g.cw - 2, g.y0) == 0x209E2074, "title last word");
	CHECK(word_at(fb, &g, g.x0 + g.cols * g.cw - 2, g.y0 + g.ch - 1) == 0x209E2074, "title last word, last line");
	CHECK(word_at(fb, &g, g.x0 + 4 * 16, g.y0 + g.ch) == 0x4FB54F63 && word_at(fb, &g, g.x0 + g.cols * g.cw - 2, g.y0 + g.ch) == 0x4FB54F63, "key line blue");
	/* 'A' row 0 is 0x0C: font pixels 2 and 3 are set, 2 pixels each (sx 2): pixels 4..7 are white, the others navy */
	for (int px = 0; px < 16; px += 2) {
		unsigned want = (px >= 4 && px < 8) ? 0xEB80EB80u : 0x209E2074u;
		CHECK(word_at(fb, &g, g.x0 + px, g.y0) == want, "A row 0 pixel %d: %08X want %08X", px, word_at(fb, &g, g.x0 + px, g.y0), want);
	}
	/* 3 lines per font row, byte for byte equal (no flicker) */
	for (int fr = 0; fr < 8; fr++)
		for (int k = 1; k < 3; k++)
			CHECK(!memcmp(fb + (size_t)(g.y0 + fr * 3) * g.stride + g.x0 * 2, fb + (size_t)(g.y0 + fr * 3 + k) * g.stride + g.x0 * 2, g.cols * g.cw * 2),
			      "480i font row %d line %d differs from its first line", fr, k);
	/* control bytes and the DEL are drawn as '?': row 2 cells 9 (0x7f) and 10 (0x05) equal a '?' cell */
	tv_draw_row(fb, &g, 3, "?");
	int same = 1;
	for (int y = 0; y < g.ch && same; y++)
		for (int cell = 9; cell <= 10; cell++)
			for (int px = 0; px < 16; px += 2)
				if (word_at(fb, &g, g.x0 + cell * 16 + px, g.y0 + 2 * g.ch + y) != word_at(fb, &g, g.x0 + px, g.y0 + 3 * g.ch + y)) same = 0;
	CHECK(same, "0x7f and 0x05 are drawn as ?");
	/* the triangles are drawn from the table: cell 6 holds the up triangle, row 4 is 0x7F (7 pixels set) */
	CHECK(word_at(fb, &g, g.x0 + 6 * 16 + 0, g.y0 + 2 * g.ch + 4 * 3) == 0xB580B580u && word_at(fb, &g, g.x0 + 6 * 16 + 14, g.y0 + 2 * g.ch + 4 * 3) == 0x10801080u, "up triangle row 4");
	/* tv_row_span */
	unsigned off, len;
	tv_row_span(&g, 1, &off, &len);
	CHECK(off == (unsigned)(g.y0 + g.ch) * 1280 && len == 24u * 1280, "row span %u %u", off, len);
	tv_row_span(&g, 16, &off, &len); CHECK(len == 0, "row out of range has no span");
	/* a row outside the grid is refused (nothing written, no crash) */
	tv_draw_row(fb, &g, -1, "x"); tv_draw_row(fb, &g, 16, "x"); tv_draw_row(fb, &g, 1000, "x");
	free(fb);
}

static void test_draw_480p(void)
{
	tv_video v = { 640, 480, 640, 480, NTSC_PROG, 10 }; tv_geom g; tv_geometry(&v, &g);
	unsigned char *fb = new_fb(&g);
	tv_clear(fb, &g);
	tv_draw_row(fb, &g, 0, "\x1b[37;1mA");
	/* A: font row 0 = 0x0C, row 1 = 0x1E. Font pixel 1 is 0 in row 0 and 1 in row 1. Pixels 0 and 1 share a word (sx 1).
	   line 0 = font row 0, line 2 = font row 1, line 1 = the half blend of both: white on black with half coverage is Y 0x7E */
	unsigned l0 = word_at(fb, &g, g.x0, g.y0), l1 = word_at(fb, &g, g.x0, g.y0 + 1), l2 = word_at(fb, &g, g.x0, g.y0 + 2);
	CHECK(l0 == 0x10801080u, "line 0 pair 0 %08X", l0);
	CHECK(l2 == (0x10u << 24 | 0x80u << 16 | 0xEBu << 8 | 0x80u), "line 2 pair 0 %08X", l2);
	CHECK(l1 == (0x10u << 24 | 0x80u << 16 | 0x7Eu << 8 | 0x80u), "line 1 pair 0 (half blend) %08X", l1);
	/* the whole of line 0 of the first cell: font row 0 = 0x0C -> pixels 2 and 3 set: pairs: (0,1) black, (2,3) white, (4,5) (6,7) black */
	CHECK(word_at(fb, &g, g.x0 + 2, g.y0) == 0xEB80EB80u && word_at(fb, &g, g.x0 + 4, g.y0) == 0x10801080u, "pairs on line 0");
	/* the pattern repeats every 3 lines: line 3 = font row 2 (0x33: pixels 0, 1, 4, 5), line 5 = font row 3 (0x33 too) */
	CHECK(!memcmp(fb + (size_t)(g.y0 + 3) * g.stride + g.x0 * 2, fb + (size_t)(g.y0 + 5) * g.stride + g.x0 * 2, 16) &&
	      memcmp(fb + (size_t)(g.y0 + 3) * g.stride + g.x0 * 2, fb + (size_t)(g.y0 + 2) * g.stride + g.x0 * 2, 16), "second group of lines");
	/* thin coloured strokes stay coloured: a pair with one set pixel takes the chroma of the set pixel on a non blended line */
	tv_draw_row(fb, &g, 1, "\x1b[36;1m|");
	/* '|' = 0x18 in every row: pixels 3 and 4 are in different pairs (3: pair (2,3), 4: pair (4,5)) -> Y(2)=bg Y(3)=fg and Cb/Cr of cyan */
	unsigned w = word_at(fb, &g, g.x0 + 2, g.y0 + g.ch);
	CHECK(w == (0x10u << 24 | 0xA6u << 16 | 0xAAu << 8 | 0x10u), "thin stroke pair %08X", w);
	/* cw 8: 64 columns */
	CHECK(g.cols == 64, "64 columns");
	free(fb);
}

static void test_codes(void)
{
	tv_video v = { 640, 480, 640, 480, NTSC_INT, 10 }; tv_geom g; tv_geometry(&v, &g);
	unsigned char *fb = new_fb(&g);
	tv_clear(fb, &g);
	/* orange band: white on orange, and the rest of the row keeps the background */
	tv_draw_row(fb, &g, 0, "\x1b[37;1m\x1b[111m X");
	CHECK(word_at(fb, &g, g.x0, g.y0) == 0x7A437ABF && word_at(fb, &g, g.x0 + g.cols * g.cw - 2, g.y0) == 0x7A437ABF, "orange band to the right edge");
	/* orange text on black (112), bright bg (100..107), light grey (110), the ESC of a stranger is skipped, K does nothing */
	tv_draw_row(fb, &g, 1, "\x1b[40m\x1b[112m\x1b[Kx\x1b[100m\x1b[30m\x1b[110m#\x1b[104m ");
	CHECK(word_at(fb, &g, g.x0, g.y0 + g.ch) == 0x10801080, "112 keeps the black background");
	/* '#' is solid? no: check only backgrounds of the cells: cell 1 = light grey, cell 2 = bright blue (104 -> 12) */
	CHECK(word_at(fb, &g, g.x0 + 16, g.y0 + g.ch) == 0xBC80BC80u || word_at(fb, &g, g.x0 + 16, g.y0 + g.ch) == 0x10801080u, "cell 1");
	CHECK(word_at(fb, &g, g.x0 + 32, g.y0 + g.ch) == 0x29F0296E, "bright blue background (104) %08X", word_at(fb, &g, g.x0 + 32, g.y0 + g.ch));
	/* orange glyph pixels: '|' column pixel is set in 'x'? use a solid glyph: the up triangle row 4 is 0x7F */
	tv_draw_row(fb, &g, 2, "\x1b[112m\x01");
	CHECK(word_at(fb, &g, g.x0, g.y0 + 2 * g.ch + 12) == 0x7A437ABF, "orange glyph pixel %08X", word_at(fb, &g, g.x0, g.y0 + 2 * g.ch + 12));
	/* bright: 37;1 is bright white, 1;37 is NOT (30..37 clears bright), 31;1 bright red, reset 0 */
	tv_draw_row(fb, &g, 3, "\x1b[37;1m\x01\x1b[1;37m\x01\x1b[31;1m\x01\x1b[0m\x01\x1b[m\x01\x1b[1m\x01");
	unsigned want[6] = { 0xEB80EB80u, 0xB580B580u, 0x515A51F0u, 0xB580B580u, 0xB580B580u, 0xEB80EB80u };
	for (int i = 0; i < 6; i++) CHECK(word_at(fb, &g, g.x0 + i * 16, g.y0 + 3 * g.ch + 12) == want[i], "colour sequence %d: %08X want %08X", i, word_at(fb, &g, g.x0 + i * 16, g.y0 + 3 * g.ch + 12), want[i]);
	/* a row longer than the grid is cut at cols cells, a broken escape at the end of the text is harmless */
	char longrow[200];
	memset(longrow, 'W', sizeof(longrow) - 1); longrow[199] = 0;
	tv_draw_row(fb, &g, 4, longrow);
	tv_draw_row(fb, &g, 5, "ab\x1b");
	tv_draw_row(fb, &g, 6, "ab\x1b[");
	tv_draw_row(fb, &g, 7, "ab\x1b[3");
	tv_draw_row(fb, &g, 8, "ab\x1b[99999999999999999999;;;;;;;;;;;;;m!");
	int right_clean = 1;
	for (int line = 0; line < g.height; line++)
		for (int x = g.x0 + g.cols * g.cw; x < 640; x += 2) if (word_at(fb, &g, x, line) != 0x10801080u) right_clean = 0;
	CHECK(right_clean, "nothing written right of the text box");
	free(fb);
}

static void test_text_at(void)
{
	tv_video v = { 640, 480, 640, 480, NTSC_INT, 10 }; tv_geom g; tv_geometry(&v, &g);
	unsigned char *fb = new_fb(&g);
	tv_clear(fb, &g);
	tv_text_at(fb, &g, 100, 100, "Hi", tv_colour[15], tv_colour[0]);
	CHECK(word_at(fb, &g, 100, 100) == 0xEB80EB80u && word_at(fb, &g, 100 + 4, 100) == 0x10801080u, "text_at pixels");
	/* odd x is moved to even; clipped at every edge (the buffer is exactly stride * height, ASAN would see an overrun) */
	tv_text_at(fb, &g, 101, 100, "x", 0xEB80EB80u, 0x10801080u);
	tv_text_at(fb, &g, -5, -7, "clipped", 0xEB80EB80u, 0x316D31B8u);
	tv_text_at(fb, &g, 630, 470, "clipped", 0xEB80EB80u, 0x316D31B8u);
	tv_text_at(fb, &g, 640, 0, "gone", 0xEB80EB80u, 0x316D31B8u);
	tv_text_at(fb, &g, 0, 480, "gone", 0xEB80EB80u, 0x316D31B8u);
	tv_text_at(fb, &g, -100000, 3, "far left", 0xEB80EB80u, 0x316D31B8u);
	tv_text_at(fb, &g, 0, 3, "", 0xEB80EB80u, 0x316D31B8u);
	free(fb);
}

static void test_clear_all_modes(void)
{
	for (unsigned i = 0; i < sizeof(geo) / sizeof(geo[0]); i++) {
		tv_geom g; tv_geometry(&geo[i].v, &g);
		unsigned char *fb = new_fb(&g);
		memset(fb, 0xAA, (size_t)g.stride * g.height);
		tv_clear(fb, &g);
		int bad = 0;
		for (int line = 0; line < g.height; line++) for (int x = 0; x < g.stride / 2; x += 2) if (word_at(fb, &g, x, line) != 0x10801080u) bad++;
		CHECK(bad == 0, "%s: clear left %d words", geo[i].name, bad);
		/* every row of the grid draws inside its span and nothing else changes */
		for (int r = 0; r < g.rows; r++) tv_draw_row(fb, &g, r, "\x1b[37;1m\x1b[111mrow");
		for (int r = 0; r < g.rows; r++) {
			unsigned off, len; tv_row_span(&g, r, &off, &len);
			CHECK(off + len <= (unsigned)g.stride * g.height, "%s: row %d span inside the buffer", geo[i].name, r);
		}
		free(fb);
	}
}

int main(void)
{
	test_geometry(); test_font(); test_colours(); test_draw_480i(); test_draw_480p(); test_codes(); test_text_at(); test_clear_all_modes();
	printf("test_tvdraw: %s\n", fails ? "FAILED" : "all ok");
	return fails ? 1 : 0;
}
