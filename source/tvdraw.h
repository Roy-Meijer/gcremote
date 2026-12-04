/* tvdraw.h - draws the TV text rows and the test picture into a YCbCr 4:2:2 framebuffer (no libogc: tested on Linux) */
#ifndef TVDRAW_H
#define TVDRAW_H

#define TV_MAX_COLS 90
#ifndef TV_MAX_ROWS
#define TV_MAX_ROWS 48
#endif

/* what main.c knows about the video mode (all from rmode, never efbHeight) and the margin in use (percent PER SIDE, 0..15; TV_MARGIN_AUTO = per mode: 1 in 480p and 576p, 5 in the interlaced and the 240p / 288p modes) */
#ifndef TV_MARGIN_AUTO
#define TV_MARGIN_AUTO (-1)
#endif
typedef struct { int fb_width, xfb_height, vi_width, vi_height, tvmode, margin; } tv_video;
/* width, height: framebuffer pixels and lines; stride: bytes per line; sx: font scale across (cw / 8); cw x ch: one cell;
   cols x rows: the text grid; x0, y0: where the grid starts; mx, my: the margin per side; margin: the percent per side in use (auto resolved) */
typedef struct { int width, height, stride, sx, cw, ch, cols, rows, x0, y0, mx, my, margin; } tv_geom;

/* colour words (Y0 Cb Y1 Cr) of the console colours 0..15, then 16 darkest navy, 17 medium dark blue, 18 light grey, 19 orange */
extern const unsigned tv_colour[20];

void tv_geometry(const tv_video *v, tv_geom *g);
void tv_clear(unsigned char *fb, const tv_geom *g);                                 /* every line black, stride included */
void tv_draw_row(unsigned char *fb, const tv_geom *g, int row, const char *text);   /* "" = blank row */
void tv_row_span(const tv_geom *g, int row, unsigned *offset, unsigned *bytes);     /* what one row touches */
void tv_text_at(unsigned char *fb, const tv_geom *g, int x, int y, const char *text, unsigned fg, unsigned bg);
void tv_draw_test(unsigned char *fb, const tv_video *v, const tv_geom *g);          /* the test picture (7.3) */

#endif
