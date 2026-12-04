/*
 * ui.h - the prompt on the GBA screen (mode 3, 240x160, 15-bit colour): "gcremote", "Insert a cartridge" and the state
 * (waiting / reading / cartridge found / removed) in a tiny 5x7 font of its own (the BIOS has no font). Pure drawing into
 * a pixel buffer, so tests/ can render it on the host. States are the watch.h WS_* numbers.
 */
#ifndef UI_H
#define UI_H
#include <stdint.h>
#include "watch.h"

#define UI_W 240
#define UI_H_PX 160
#define UI_COL(r, g, b) ((uint16_t)((r) | (g) << 5 | (b) << 10))       /* 0..31 each */

static const struct { char c; char row[7][6]; } ui_font[] = {
	{ 'a', { ".....", ".....", ".###.", "....#", ".####", "#...#", ".####" } },
	{ 'c', { ".....", ".....", ".####", "#....", "#....", "#....", ".####" } },
	{ 'd', { "....#", "....#", ".##.#", "#..##", "#...#", "#..##", ".##.#" } },
	{ 'e', { ".....", ".....", ".###.", "#...#", "#####", "#....", ".###." } },
	{ 'f', { "..##.", ".#...", "####.", ".#...", ".#...", ".#...", ".#..." } },
	{ 'g', { ".....", ".####", "#...#", "#...#", ".####", "....#", ".###." } },
	{ 'i', { "..#..", ".....", ".##..", "..#..", "..#..", "..#..", ".###." } },
	{ 'm', { ".....", ".....", "##.#.", "#.#.#", "#.#.#", "#.#.#", "#.#.#" } },
	{ 'n', { ".....", ".....", "#.##.", "##..#", "#...#", "#...#", "#...#" } },
	{ 'o', { ".....", ".....", ".###.", "#...#", "#...#", "#...#", ".###." } },
	{ 'r', { ".....", ".....", "#.##.", "##..#", "#....", "#....", "#...." } },
	{ 's', { ".....", ".....", ".####", "#....", ".###.", "....#", "####." } },
	{ 't', { ".#...", ".#...", "####.", ".#...", ".#...", ".#..#", "..##." } },
	{ 'u', { ".....", ".....", "#...#", "#...#", "#...#", "#..##", ".##.#" } },
	{ 'v', { ".....", ".....", "#...#", "#...#", "#...#", ".#.#.", "..#.." } },
	{ 'w', { ".....", ".....", "#...#", "#...#", "#.#.#", "#.#.#", ".#.#." } },
	{ 'I', { ".###.", "..#..", "..#..", "..#..", "..#..", "..#..", ".###." } },
};

/* the width of a text in pixels at this scale (6 columns per character, the last gap not counted) */
static inline int ui_text_w(const char *s, int scale)
{
	int n = 0;
	while (*s++) n++;
	return n ? (n * 6 - 1) * scale : 0;
}

static inline void ui_fill(volatile uint16_t *vram, uint16_t col)
{
	for (int i = 0; i < UI_W * UI_H_PX; i++) vram[i] = col;
}

/* the text centred, its top at row y */
static inline void ui_text(volatile uint16_t *vram, int y, const char *s, int scale, uint16_t col)
{
	int x0 = (UI_W - ui_text_w(s, scale)) / 2;
	for (; *s; s++, x0 += 6 * scale) {
		for (unsigned g = 0; g < sizeof(ui_font) / sizeof(ui_font[0]); g++) {
			if (ui_font[g].c != *s) continue;
			for (int r = 0; r < 7; r++)
				for (int c = 0; c < 5; c++)
					if (ui_font[g].row[r][c] == '#')
						for (int dy = 0; dy < scale; dy++)
							for (int dx = 0; dx < scale; dx++) {
								int px = x0 + c * scale + dx, py = y + r * scale + dy;
								if (px >= 0 && px < UI_W && py >= 0 && py < UI_H_PX) vram[py * UI_W + px] = col;
							}
		}
	}
}

/* what is shown for a watch state: a candidate that has been seen once still counts as waiting */
static inline int ui_shown(int state) { return state == WS_SEEN ? WS_WAIT : state; }

static inline const char *ui_state_text(int state)
{
	switch (ui_shown(state)) {
	case WS_READING: return "reading";
	case WS_FOUND: return "cartridge found";
	case WS_REMOVED: return "removed";
	default: return "waiting";
	}
}

/* the whole prompt; the background colour says the state at a glance */
static inline void ui_draw(volatile uint16_t *vram, int state)
{
	int s = ui_shown(state);
	ui_fill(vram, s == WS_FOUND ? UI_COL(0, 12, 0) : s == WS_REMOVED ? UI_COL(14, 0, 0) : s == WS_READING ? UI_COL(12, 9, 0) : UI_COL(0, 0, 12));
	ui_text(vram, 24, "gcremote", 3, UI_COL(31, 31, 31));
	ui_text(vram, 72, "Insert a cartridge", 2, UI_COL(31, 31, 31));
	ui_text(vram, 112, ui_state_text(state), 2, UI_COL(31, 31, 0));
}
#endif
