/* The rules the GBA payload uses to wait for a cartridge (gba/watch.h) and its screen (gba/ui.h), on the host.
 * usage: test_gbawatch <a header file made by gbahdr.py> */
#include <stdio.h>
#include <string.h>
#include "../gba/watch.h"
#include "../gba/ui.h"

static int fails, passes;
#define CHECK(c) do { if (c) passes++; else { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static void make(uint8_t *h, int variant)
{
	memset(h, 0, WATCH_LEN);
	memcpy(h + 4, watch_logo, sizeof(watch_logo));
	memcpy(h + 0xA0, "GAME ONE    ", 12);
	h[0xA0 + 4] = '0' + variant;
	h[0xB2] = 0x96;
	h[0xBD] = watch_checksum(h);
}

static uint8_t A[WATCH_LEN], B[WATCH_LEN], BAD[WATCH_LEN], EMPTY[WATCH_LEN];
static uint16_t vram[UI_W * UI_H_PX];

static int pixels(int y, int h, uint16_t col)
{
	int n = 0;
	for (int i = y * UI_W; i < (y + h) * UI_W; i++) n += vram[i] == col;
	return n;
}

int main(int argc, char **argv)
{
	make(A, 1); make(B, 2);
	memcpy(BAD, A, WATCH_LEN); BAD[0x40] ^= 1;                              /* a logo byte wrong */
	memset(EMPTY, 0xFF, WATCH_LEN);

	/* what is a header */
	CHECK(watch_header_ok(A) && watch_header_ok(B));
	CHECK(!watch_header_ok(BAD) && !watch_header_ok(EMPTY));
	uint8_t C[WATCH_LEN]; memcpy(C, A, WATCH_LEN); C[0xA3] ^= 0x10;          /* checksum wrong */
	CHECK(!watch_header_ok(C));
	if (argc > 1) {
		FILE *f = fopen(argv[1], "rb"); uint8_t F[WATCH_LEN];
		CHECK(f && fread(F, 1, WATCH_LEN, f) == WATCH_LEN && watch_header_ok(F));        /* the python tests make the same header */
		if (f) fclose(f);
	}
	CHECK(watch_stable(A, A) && !watch_stable(A, B) && !watch_stable(BAD, BAD));

	/* appears late: nothing for a while, then two stable checks, then measured, then reported */
	watch_t w; watch_init(&w);
	for (int i = 0; i < 5; i++) CHECK(watch_tick(&w, EMPTY, EMPTY) == WE_NONE && w.state == WS_WAIT);
	CHECK(watch_tick(&w, A, A) == WE_NONE && w.state == WS_SEEN);              /* one stable check is not enough */
	CHECK(watch_tick(&w, A, A) == WE_READING && w.state == WS_READING);
	watch_found(&w, 1);
	CHECK(w.state == WS_FOUND && !memcmp(w.hdr, A, WATCH_LEN));
	CHECK(watch_verify(&w, A, A) == 1 && w.state == WS_FOUND);
	for (int i = 0; i < 4; i++) CHECK(watch_tick(&w, A, A) == WE_NONE && w.state == WS_FOUND);

	/* a single bad check while reported is not a removal (a flaky contact); two in a row are */
	CHECK(watch_tick(&w, EMPTY, EMPTY) == WE_NONE && w.state == WS_FOUND);
	CHECK(watch_tick(&w, A, A) == WE_NONE && w.state == WS_FOUND && w.miss == 0);
	CHECK(watch_tick(&w, A, BAD) == WE_NONE && w.state == WS_FOUND);          /* the two reads of one check differ */
	CHECK(watch_tick(&w, EMPTY, EMPTY) == WE_REMOVED && w.state == WS_REMOVED);
	CHECK(watch_verify(&w, A, A) == 0);                                       /* not reported any more */

	/* comes back: the same debounce again */
	CHECK(watch_tick(&w, A, A) == WE_NONE && w.state == WS_SEEN);
	CHECK(watch_tick(&w, A, A) == WE_READING);
	watch_found(&w, 1);
	CHECK(w.state == WS_FOUND);

	/* a different cartridge instead: two checks to be seen as gone, then it is a new candidate */
	CHECK(watch_tick(&w, B, B) == WE_NONE && w.state == WS_FOUND);
	CHECK(watch_tick(&w, B, B) == WE_REMOVED);
	CHECK(watch_tick(&w, B, B) == WE_NONE && w.state == WS_SEEN && !memcmp(w.cand, B, WATCH_LEN));
	CHECK(watch_tick(&w, B, B) == WE_READING);
	watch_found(&w, 1);
	CHECK(!memcmp(w.hdr, B, WATCH_LEN));

	/* verify before the console is told: a read right now that differs is gone at once */
	CHECK(watch_verify(&w, B, BAD) == -1 && w.state == WS_REMOVED);

	/* bounces during insertion: never measured, never reported */
	watch_init(&w);
	CHECK(watch_tick(&w, A, BAD) == WE_NONE && w.state == WS_WAIT);           /* the two reads differ: not even a candidate */
	CHECK(watch_tick(&w, A, A) == WE_NONE && w.state == WS_SEEN);
	CHECK(watch_tick(&w, BAD, BAD) == WE_BOUNCE && w.state == WS_WAIT);       /* it vanished again */
	CHECK(watch_tick(&w, A, A) == WE_NONE && w.state == WS_SEEN);
	CHECK(watch_tick(&w, A, BAD) == WE_BOUNCE && w.state == WS_WAIT);
	CHECK(watch_tick(&w, A, A) == WE_NONE && w.state == WS_SEEN);
	CHECK(watch_tick(&w, B, B) == WE_NONE && w.state == WS_SEEN && !memcmp(w.cand, B, WATCH_LEN));   /* another one: counting starts again */
	CHECK(watch_tick(&w, B, B) == WE_READING);
	watch_found(&w, 0);                                                       /* it went while it was measured */
	CHECK(w.state == WS_WAIT);
	CHECK(watch_verify(&w, B, B) == 0);

	memcpy(C + 0xA0, "FULL12/TITLETEST01", 18); /* twelve title characters and the six-byte ID */
	char filename[27];
	ui_filename(filename, C, ".gba");
	CHECK(!strcmp(filename, "FULL12_TITLE [TEST01].gba"));
	ui_filename(filename, C, ".sav");
	CHECK(!strcmp(filename, "FULL12_TITLE [TEST01].sav"));
	ui_draw(vram, WS_FOUND, C, 512);
	CHECK(vram[0] == UI_BG && pixels(12, 8, UI_MINT) > 0);
	CHECK(pixels(72, 8, UI_TEXT) > 100 && pixels(88, 8, UI_TEXT) > 100);
	ui_draw(vram, WS_FOUND, C, 0);
	CHECK(pixels(88, 8, UI_TEXT) == 0 && pixels(88, 8, UI_DIM) > 0);
	ui_draw(vram, WS_REMOVED, C, 512);
	CHECK(pixels(88, 8, UI_TEXT) == 0 && pixels(55, 8, UI_AMBER) > 0);

	ui_footer(vram, UI_ROM, WS_FOUND);
	CHECK(pixels(UI_BAR_Y, UI_BAR_H, UI_TRACK) == UI_BAR_W * UI_BAR_H);
	unsigned halfway = ui_progress(16u << 20, 32u << 20);
	CHECK(halfway == 100 && ui_progress(0, 512) == 0 && ui_progress(512, 512) == 200);
	for (unsigned i = 0; i < halfway; i++) ui_bar_column(vram, i);
	CHECK(pixels(UI_BAR_Y, UI_BAR_H, UI_MINT) == 500 && pixels(UI_BAR_Y, UI_BAR_H, UI_TRACK) == 500);
	ui_footer(vram, UI_DONE, WS_FOUND);
	CHECK(pixels(UI_BAR_Y, UI_BAR_H, UI_MINT) == 1000 && pixels(UI_BAR_Y, UI_BAR_H, UI_TRACK) == 0);
	ui_footer(vram, UI_IDLE, WS_FOUND);
	CHECK(pixels(UI_BAR_Y, UI_BAR_H, UI_MINT) == 0);
	char status[UI_INFO_LEN + 1];
	ui_status_text(status, 0, 0, 0);
	CHECK(!strcmp(status, "0%                       "));
	ui_status_text(status, ui_percent(1u << 20, 8u << 20), UI_TICKS / 2, 0); /* 12 percent, but under a second */
	CHECK(!strcmp(status, "12%                      "));
	ui_status_text(status, ui_percent(2u << 20, 8u << 20), 4 * UI_TICKS, 0); /* a quarter in 4 s: 12 s to go */
	CHECK(!strcmp(status, "25%             0:12 left"));
	ui_status_text(status, 2, 10000 * UI_TICKS, 0);                          /* absurd estimates are capped */
	CHECK(!strcmp(status, "2%             99:59 left"));
	ui_status_text(status, 100, 74 * UI_TICKS, 1);
	CHECK(!strcmp(status, "100%            took 1:14"));
	CHECK(ui_percent(0, 512) == 0 && ui_percent(508, 512) == 99 && ui_percent(512, 512) == 100 && ui_percent(16u << 20, 32u << 20) == 50);
	int same = 1;                                                              /* digits without division: as printf has them */
	for (unsigned s = 0; s <= 5999; s++) {
		char mine[16], ref[16];
		*ui_put_time(mine, s) = 0;
		snprintf(ref, sizeof(ref), "%u:%02u", s / 60, s % 60);
		if (strcmp(mine, ref)) same = 0;
	}
	CHECK(same);
	ui_info_char(vram, 0, '7');
	CHECK(pixels(UI_INFO_Y, 8, UI_DIM) > 0 && pixels(UI_INFO_Y, 8, UI_PANEL) > 0);
	int seven = pixels(UI_INFO_Y, 8, UI_DIM);
	for (int row = 0; row < 8; row++) ui_info_row(vram, 1, '7', row);          /* row by row gives the same character */
	CHECK(pixels(UI_INFO_Y, 8, UI_DIM) == 2 * seven);
	ui_info_char(vram, 0, ' ');
	ui_info_char(vram, 1, ' ');
	CHECK(pixels(UI_INFO_Y, 8, UI_DIM) == 0);
	if (argc > 2) {                                                            /* picture for looking at: argv[2] = state */
		ui_draw(vram, argv[2][0] - '0', C, 512);
		for (int y = 0; y < UI_H_PX; y += 2) { for (int x = 0; x < UI_W; x += 2) putchar(vram[y * UI_W + x] == vram[0] ? ' ' : '#'); putchar('\n'); }
	}
	printf("gbawatch: %d passed, %d failed\n", passes, fails);
	return fails != 0;
}
