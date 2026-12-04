/*
 * GBA side of the link cable: sent by gcremote as a multiboot program.
 * Based on FIX94's GBA Link Cable Dumper (MIT, Copyright (C) 2016 FIX94); BIOS dump by Dark Fader.
 * Changes: no libgba, JOYSTAT flag 0x20 tells the GameCube it runs, and the cartridge slot is watched all the time:
 * about once per second the header is read (twice, a frame apart), and a cartridge counts only when a valid header
 * (Nintendo logo, checksum) is stable for two checks in a row (watch.h). Only then it is measured (JOYSTAT flag 0x10
 * while that runs, so the GameCube knows to ask again later) and reported; removal is noticed the same way. The
 * screen shows the state (ui.h). The slot is only read here; the save write below is the one approved write.
 * The GameCube asks with the same exchange as before: a cartridge that is not (or no longer) reported answers
 * as no cartridge (size 0xFFFFFFFF).
 */
#include "cart.h"
#include "watch.h"
#include "ui.h"

#define JOY_WRITE 2              /* the GameCube wrote JOYRE */
#define JOY_READ  4              /* the GameCube read JOYTR */
#define JOY_RW    6
#define ST_RUNNING 0x20          /* JOYSTAT: the payload runs */
#define ST_BUSY    0x10          /* JOYSTAT: measuring a cartridge right now, ask again later */
#define TICK_FRAMES 60           /* about one second */

static watch_t w;
static s32 gamesize = -1;
static u32 savesize;
static int shown = -1;

static void show(void)
{
	int s = ui_shown(w.state);
	if (s != shown) { shown = s; ui_draw(VRAM, s); }
}

static void wait_frame(void) { while (REG_VCOUNT >= 160); while (REG_VCOUNT < 160); }

static void read_hdr(u32 *h) { for (u32 i = 0; i < WATCH_LEN / 4; i++) h[i] = *(vu32 *)(0x08000000 + 4 * i); }

/* two reads a frame apart: a cartridge that is going in or out does not give the same bytes twice */
static void read_pair(u32 *a, u32 *b) { read_hdr(a); wait_frame(); read_hdr(b); }

static void tick(void)
{
	u32 a[WATCH_LEN / 4], b[WATCH_LEN / 4];
	read_pair(a, b);
	if (watch_tick(&w, (u8 *)a, (u8 *)b) == WE_READING) {
		show();
		REG_JOYSTAT = ST_RUNNING | ST_BUSY;
		gamesize = game_size();
		savesize = gamesize < 0 ? 0 : SaveSize(save_data, gamesize);
		read_pair(a, b);                                       /* still the same one after the measuring? */
		watch_found(&w, gamesize >= 0 && watch_stable((u8 *)a, (u8 *)b) && !memcmp(a, w.cand, WATCH_LEN));
		REG_JOYSTAT = ST_RUNNING;
	}
	show();
}

static void wait_write(void) { while (!(REG_HS_CTRL & JOY_WRITE)); REG_HS_CTRL |= JOY_RW; }
static void wait_read(void) { while (!(REG_HS_CTRL & JOY_READ)); REG_HS_CTRL |= JOY_RW; }

int main(void)
{
	u32 i, frames = 0;
	int in_vblank = 0;
	REG_DISPCNT = 0x0403;                                  /* mode 3: the prompt says it runs */
	watch_init(&w);
	show();
	REG_JOYTR = 0;
	REG_JOYSTAT = ST_RUNNING;
	REG_SNDSTAT = 0;
	REG_SNDBIAS = 0;
	REG_WAITCNT = 0x0317;                                  /* wait states for EEPROM access */
	REG_HS_CTRL |= JOY_RW;
	for (;;) {
		if (REG_HS_CTRL & JOY_READ) {
			REG_HS_CTRL |= JOY_RW;
			/* the cartridge is reported only while a read right now still matches the one that was measured */
			u32 hdr[WATCH_LEN / 4], b2[WATCH_LEN / 4];
			int have = 0;
			if (w.state == WS_FOUND) {
				read_pair(hdr, b2);
				have = watch_verify(&w, (u8 *)hdr, (u8 *)b2) > 0;
			}
			REG_JOYTR = have ? (u32)gamesize : 0xFFFFFFFF;
			wait_write();
			REG_JOYTR = have ? savesize : 0;
			wait_write();
			if (!have) { REG_JOYTR = 0; show(); continue; }
			for (i = 0; i < 0xC0; i += 4) {
				REG_JOYTR = hdr[i / 4];
				wait_read();
			}
			REG_JOYTR = 0;
			wait_write();
			u32 cmd = REG_JOYRE;
			u32 ime = REG_IME;
			if (cmd == 1) {                                    /* the whole ROM */
				REG_IME = 0;
				for (i = 0; i < (u32)gamesize; i += 4) {
					REG_JOYTR = *(vu32 *)(0x08000000 + i);
					wait_read();
				}
				REG_IME = ime;
			} else if (cmd == 2) {                             /* read the save */
				REG_IME = 0;
				get_save(savesize);
				REG_IME = ime;
				REG_JOYTR = savesize;
				wait_write();
				for (i = 0; i < savesize; i += 4) {
					REG_JOYTR = *(vu32 *)(save_data + i);
					wait_read();
				}
			} else if (cmd == 3 || cmd == 4) {                 /* write or clear the save */
				REG_JOYTR = savesize;
				if (cmd == 3) {
					for (i = 0; i < savesize; i += 4) {
						wait_write();
						*(vu32 *)(save_data + i) = REG_JOYRE;
					}
				} else memset(save_data, 0, savesize);
				REG_IME = 0;
				put_save(savesize);
				REG_IME = ime;
				REG_JOYTR = 0;
				wait_write();
			}
			REG_JOYTR = 0;
		} else if (REG_HS_CTRL & JOY_WRITE) {
			REG_HS_CTRL |= JOY_RW;
			if (REG_JOYRE == 5) {                              /* the BIOS, 16 KB */
				u32 ime = REG_IME;
				REG_IME = 0;
				for (i = 0; i < 0x4000; i += 4) {
					REG_JOYTR = bios_word(i);
					wait_read();
				}
				REG_IME = ime;
			}
			REG_JOYTR = 0;
		} else {                                           /* idle: the cartridge slot is checked about once a second */
			if (REG_VCOUNT >= 160) {
				if (!in_vblank) {
					in_vblank = 1;
					if (++frames >= TICK_FRAMES) { frames = 0; tick(); }
				}
			} else in_vblank = 0;
		}
	}
}
