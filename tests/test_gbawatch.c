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

static int pixels(uint16_t col) { int n = 0; for (int i = 0; i < UI_W * UI_H_PX; i++) n += vram[i] == col; return n; }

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

	/* the screen: every letter exists, every line fits, each state has its own picture */
	const char *lines[] = { "gcremote", "Insert a cartridge", "waiting", "reading", "cartridge found", "removed" };
	for (unsigned i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
		for (const char *c = lines[i]; *c; c++) {
			int have = *c == ' ';
			for (unsigned g = 0; g < sizeof(ui_font) / sizeof(ui_font[0]); g++) have |= ui_font[g].c == *c;
			CHECK(have);
		}
		CHECK(ui_text_w(lines[i], i == 0 ? 3 : 2) <= UI_W - 16);
	}
	CHECK(!strcmp(ui_state_text(WS_WAIT), "waiting") && !strcmp(ui_state_text(WS_SEEN), "waiting"));
	CHECK(!strcmp(ui_state_text(WS_READING), "reading") && !strcmp(ui_state_text(WS_FOUND), "cartridge found") && !strcmp(ui_state_text(WS_REMOVED), "removed"));
	uint16_t bgs[5];
	for (int s = 0; s < 5; s++) {
		ui_draw((volatile uint16_t *)vram, s);
		bgs[s] = vram[0];
		CHECK(pixels(UI_COL(31, 31, 31)) > 300 && pixels(UI_COL(31, 31, 0)) > 100);          /* the title and the state were drawn */
		CHECK(vram[UI_W * UI_H_PX - 1] == vram[0]);
	}
	CHECK(bgs[WS_WAIT] == bgs[WS_SEEN] && bgs[WS_WAIT] != bgs[WS_READING] && bgs[WS_READING] != bgs[WS_FOUND] && bgs[WS_FOUND] != bgs[WS_REMOVED] && bgs[WS_WAIT] != bgs[WS_REMOVED]);
	if (argc > 2) {                                                            /* picture for looking at: argv[2] = state */
		ui_draw((volatile uint16_t *)vram, argv[2][0] - '0');
		for (int y = 0; y < UI_H_PX; y += 2) { for (int x = 0; x < UI_W; x += 2) putchar(vram[y * UI_W + x] == vram[0] ? ' ' : '#'); putchar('\n'); }
	}
	printf("gbawatch: %d passed, %d failed\n", passes, fails);
	return fails != 0;
}
