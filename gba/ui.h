/* Native 240x160 link-cable display, using the same palette as the TV and hero. */
#ifndef UI_H
#define UI_H
#include <stdint.h>
#include "watch.h"
#include "names.h"
#include "../source/theme.h"
#include "../source/tvfont.h"

#define UI_W 240
#define UI_H_PX 160
#define UI_RGB(rgb) UI_RGB_(rgb)
#define UI_RGB_(r, g, b) ((uint16_t)(((r) >> 3) | ((g) >> 3) << 5 | ((b) >> 3) << 10))
#define UI_BG UI_RGB(THEME_SLATE)
#define UI_MINT UI_RGB(THEME_MINT)
#define UI_TEXT UI_RGB(THEME_TEXT)
#define UI_PANEL UI_RGB_(30, 36, 44)
#define UI_DIM UI_RGB_(176, 190, 195)
#define UI_AMBER UI_RGB_(240, 182, 91)
#define UI_TRACK UI_RGB(THEME_TITLE)
#define UI_BAR_X 20
#define UI_BAR_Y 133
#define UI_BAR_W 200
#define UI_BAR_H 5
#define UI_INFO_Y 143                      /* percentage and time left, under the bar */
#define UI_INFO_LEN 25
#define UI_TICKS 16384                     /* timer ticks per second (16.78 MHz / 1024) */

enum { UI_IDLE, UI_ROM, UI_SAVE_OUT, UI_SAVE_IN, UI_SAVE_CLEAR, UI_BIOS, UI_DONE };

static inline void ui_rect(volatile uint16_t *vram, int x, int y, int w, int h, uint16_t color)
{
	for (int row = y; row < y + h; row++)
		for (int col = x; col < x + w; col++) vram[row * UI_W + col] = color;
}

static inline void ui_panel(volatile uint16_t *vram, int y, int h)
{
	ui_rect(vram, 14, y, 212, h, UI_PANEL);
	ui_rect(vram, 12, y + 2, 216, h - 4, UI_PANEL);
}

static inline void ui_text(volatile uint16_t *vram, int x, int y, const char *s, uint16_t color)
{
	for (; *s && x <= UI_W - 8; s++, x += 8) {
		unsigned char c = *s;
		const unsigned char *glyph = tv_font[(c < 32 || c > 126 ? '_' : c) - 32];
		for (int row = 0; row < 8; row++)
			for (int col = 0; col < 8; col++)
				if (glyph[row] & (1u << col)) vram[(y + row) * UI_W + x + col] = color;
	}
}

static inline void ui_filename(char name[27], const uint8_t *hdr, const char ext[5])
{
	char title[24], code[8];
	gba_file_parts(hdr, title, code);
	strcpy(name, title[0] ? title : "Cartridge");            /* no title in the header: as cart_name on the GameCube */
	if (code[0]) {
		strcat(name, " [");
		strcat(name, code);
		strcat(name, "]");
	}
	strcat(name, ext);
}

static inline int ui_shown(int state) { return state == WS_SEEN ? WS_WAIT : state; }

static inline void ui_footer(volatile uint16_t *vram, int mode, int state)
{
	const char *label;
	switch (mode) {
	case UI_ROM: label = "Sending cartridge ROM"; break;
	case UI_SAVE_OUT: label = "Sending save"; break;
	case UI_SAVE_IN: label = "Receiving save"; break;
	case UI_SAVE_CLEAR: label = "Clearing save"; break;
	case UI_BIOS: label = "Sending system BIOS"; break;
	case UI_DONE: label = "Link transfer complete"; break;
	default: label = state == WS_FOUND ? "Ready for GameCube" : "Start from your GameCube"; break;
	}
	ui_panel(vram, 116, 40);
	ui_text(vram, 20, 121, label, mode == UI_IDLE ? UI_DIM : UI_TEXT);
	if (mode != UI_IDLE && mode != UI_SAVE_CLEAR)
		ui_rect(vram, UI_BAR_X, UI_BAR_Y, UI_BAR_W, UI_BAR_H, mode == UI_DONE ? UI_MINT : UI_TRACK);
}

static inline void ui_draw(volatile uint16_t *vram, int state, const uint8_t *hdr, uint32_t save)
{
	state = ui_shown(state);
	ui_rect(vram, 0, 0, UI_W, UI_H_PX, UI_BG);
	ui_text(vram, 12, 12, "gcremote:/", UI_TEXT);
	ui_text(vram, 92, 12, "$", UI_MINT);
	ui_text(vram, 12, 26, "Game Boy Advance link", UI_DIM);
	ui_rect(vram, 204, 12, 24, 21, UI_MINT);
	ui_rect(vram, 206, 14, 20, 17, UI_BG);
	ui_rect(vram, 209, 17, 14, 10, UI_MINT);
	for (int i = 0; i < 4; i++) ui_rect(vram, 209 + 4 * i, 24, 2, 3, UI_BG);
	ui_rect(vram, 12, 39, 216, 1, UI_TRACK);
	ui_panel(vram, 47, 66);
	if (state == WS_FOUND) {
		char name[27];
		ui_text(vram, 20, 55, "CARTRIDGE", UI_MINT);
		ui_filename(name, hdr, ".gba");
		ui_text(vram, 20, 72, name, UI_TEXT);
		if (save) {
			ui_filename(name, hdr, ".sav");
			ui_text(vram, 20, 88, name, UI_TEXT);
		} else ui_text(vram, 20, 88, "No save detected", UI_DIM);
	} else {
		ui_text(vram, 20, 55, "CARTRIDGE", state == WS_WAIT ? UI_DIM : UI_AMBER);
		ui_text(vram, 20, 72, state == WS_READING ? "Checking cartridge" :
		        state == WS_REMOVED ? "Cartridge removed" : "Insert a cartridge", UI_TEXT);
	}
	ui_footer(vram, UI_IDLE, state);
}

static inline unsigned ui_progress(uint32_t bytes, uint32_t total)
{
	/* Link words are four bytes. Divide first so a 32 MiB ROM fits the multiplication. */
	if (total < 4) return 0;
	if (bytes >= total) return UI_BAR_W;
	return (bytes / 4) * UI_BAR_W / (total / 4);
}

static inline void ui_bar_column(volatile uint16_t *vram, unsigned col)
{
	for (int row = 0; row < UI_BAR_H; row++) vram[(UI_BAR_Y + row) * UI_W + UI_BAR_X + col] = UI_MINT;
}

/* The status line is worked out and drawn between link words, from slow EWRAM: no division
 * here, and the drawing goes one 8-pixel row at a time (see transfer_wait in main.c). */
static inline unsigned ui_percent(uint32_t bytes, uint32_t total)
{
	if (total < 4 || bytes >= total) return total < 4 ? 0 : 100;
	return (bytes / 4) * 100 / (total / 4);                     /* the one division, as for the bar */
}

/* v < 10000 */
static inline char *ui_put_num(char *p, unsigned v, int width)
{
	static const uint16_t pow10[] = { 1000, 100, 10, 1 };
	int lead = 1;
	for (int k = 0; k < 4; k++) {
		char d = '0';
		while (v >= pow10[k]) { v -= pow10[k]; d++; }
		if (d != '0' || 4 - k <= width || k == 3) lead = 0;
		if (!lead) *p++ = d;
	}
	return p;
}

/* s <= 5999 */
static inline char *ui_put_time(char *p, uint32_t s)
{
	unsigned m = 0;
	while (s >= 600) { s -= 600; m += 10; }
	while (s >= 60) { s -= 60; m++; }
	p = ui_put_num(p, m, 1);
	*p++ = ':';
	return ui_put_num(p, s, 2);
}

/* "42%" on the left, "0:12 left" (or "took 0:14" when done) on the right, padded to UI_INFO_LEN. The time
 * left is only shown once there is enough to go on: 2 percent and a second. */
static inline void ui_status_text(char out[UI_INFO_LEN + 1], unsigned pct, uint32_t ticks, int finished)
{
	if (finished || pct > 100) pct = 100;
	char right[16], *r = right, *p = ui_put_num(out, pct, 1);
	*p++ = '%';
	if (finished) {
		const char *t = "took ";
		while (*t) *r++ = *t++;
		uint32_t took = (ticks + UI_TICKS / 2) / UI_TICKS;      /* a shift */
		r = ui_put_time(r, took > 5999 ? 5999 : took);
	} else if (pct >= 2 && pct < 100 && ticks >= UI_TICKS) {
		uint32_t per = ticks / pct;
		uint32_t left = per > 0xFFFFFFFFu / 100 ? 5999 : (per * (100 - pct) + UI_TICKS - 1) / UI_TICKS;
		r = ui_put_time(r, left > 5999 ? 5999 : left);
		const char *t = " left";
		while (*t) *r++ = *t++;
	}
	int n = (int)(r - right);
	while (p < out + UI_INFO_LEN - n) *p++ = ' ';
	for (int i = 0; i < n; i++) *p++ = right[i];
	*p = 0;
}

/* one pixel row of one status line character, background included */
static inline void ui_info_row(volatile uint16_t *vram, int i, char c, int row)
{
	unsigned char u = (unsigned char)c;
	unsigned bits = tv_font[(u < 32 || u > 126 ? '_' : u) - 32][row];
	volatile uint16_t *px = vram + (UI_INFO_Y + row) * UI_W + UI_BAR_X + 8 * i;
	for (int col = 0; col < 8; col++, bits >>= 1) px[col] = bits & 1 ? UI_DIM : UI_PANEL;
}

static inline void ui_info_char(volatile uint16_t *vram, int i, char c)
{
	for (int row = 0; row < 8; row++) ui_info_row(vram, i, c, row);
}
#endif
