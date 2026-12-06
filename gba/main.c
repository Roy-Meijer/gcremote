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
#define RANGE_FLAG 0x80000000u   /* JOYTR before a part of the ROM: this flag and the length that follows */

static watch_t w;
static s32 gamesize = -1;
static u32 savesize;
static int save_unclear;                                   /* an EEPROM of 512 bytes or 8 KiB: gcremote names the size (command 6) */
static int shown = -1;
static unsigned painted, target;
static unsigned completed;
static char info[UI_INFO_LEN + 1], drawn[UI_INFO_LEN + 1];
static unsigned info_pct, xfer_total, step_mask;
static int cell, cell_row;                                 /* the status line character being drawn, a row at a time */
static s32 rom_next = -1;                                  /* where the next part of a ROM copy starts: its screen goes on */

static void show(void)
{
	int s = ui_shown(w.state);
	if (s != shown) { shown = s; completed = 0; ui_draw(VRAM, s, w.hdr, savesize); }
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
		REG_JOYSTAT = ST_RUNNING | ST_BUSY;
		show();
		gamesize = game_size();
		savesize = save_size(gamesize, &save_unclear);
		read_pair(a, b);                                       /* still the same one after the measuring? */
		watch_found(&w, gamesize >= 0 && watch_stable((u8 *)a, (u8 *)b) && !memcmp(a, w.cand, WATCH_LEN));
		REG_JOYSTAT = ST_RUNNING;
	}
	show();
}

static void wait_write(void) { while (!(REG_HS_CTRL & JOY_WRITE)); REG_HS_CTRL |= JOY_RW; }
static void wait_read(void) { while (!(REG_HS_CTRL & JOY_READ)); REG_HS_CTRL |= JOY_RW; }

/* timers 0 and 1 together: 16384 ticks a second, and they run with interrupts off */
static u32 ticks(void)
{
	u32 hi, lo;
	do { hi = REG_TM1CNT_L; lo = REG_TM0CNT_L; } while (hi != REG_TM1CNT_L);
	return hi << 16 | lo;
}

static void transfer_start(int mode, u32 total)
{
	completed = painted = target = 0;
	ui_footer(VRAM, mode, shown);
	REG_TM0CNT_H = 0;
	REG_TM1CNT_H = 0;
	REG_TM0CNT_L = 0;
	REG_TM1CNT_L = 0;
	REG_TM1CNT_H = 0x84;                                   /* on, counting timer 0's overflows */
	REG_TM0CNT_H = 0x83;                                   /* on, 1024 cycles a tick */
	memset(drawn, ' ', UI_INFO_LEN);
	drawn[UI_INFO_LEN] = 0;
	cell = cell_row = 0;
	info_pct = 101;
	xfer_total = mode == UI_SAVE_CLEAR ? 0 : total;
	step_mask = total >= 0x10000 ? 4095 : 127;
	if (xfer_total) ui_status_text(info, 0, 0, 0);
	else memcpy(info, drawn, sizeof(info));
}

/* The next word is already in JOYTR (or the next write is armed), and the GameCube takes
 * the following one about 100 us after this one is taken, without waiting for us. So
 * between flag checks only one 8-pixel row of the status line or one bar column is drawn,
 * and the step work (a few 32-bit divisions every 4 KB, done while this word is still
 * waiting) stays well inside one word's time. */
static inline void transfer_wait(u16 flag, u32 bytes, u32 total)
{
	if (!(bytes & step_mask)) {
		target = ui_progress(bytes, total);
		unsigned pct = ui_percent(bytes, total);
		if (pct != info_pct) {
			info_pct = pct;
			ui_status_text(info, pct, ticks(), 0);
			if (cell_row) drawn[cell] = 0;                     /* half drawn: all of it again */
			cell = cell_row = 0;
		}
	}
	while (!(REG_HS_CTRL & flag)) {
		if (cell < UI_INFO_LEN) {
			if (!cell_row && info[cell] == drawn[cell]) cell++;
			else {
				ui_info_row(VRAM, cell, info[cell], cell_row);
				if (++cell_row == 8) { drawn[cell] = info[cell]; cell_row = 0; cell++; }
			}
		} else if (painted < target) ui_bar_column(VRAM, painted++);
	}
	REG_HS_CTRL |= JOY_RW;
}

static void transfer_done(void)
{
	u32 took = ticks();
	ui_footer(VRAM, UI_DONE, shown);
	if (xfer_total) {
		ui_status_text(info, 100, took, 1);
		for (int i = 0; i < UI_INFO_LEN; i++) ui_info_char(VRAM, i, info[i]);
	}
	REG_TM0CNT_H = 0;
	REG_TM1CNT_H = 0;
	completed = 120;
}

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
			REG_JOYTR = have ? savesize | (save_unclear ? SAVE_SIZE_UNCLEAR : 0) : 0;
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
			if (cmd == 1) {                                    /* a part of the ROM: offset and length follow; two running checks after it */
				wait_write();
				u32 off = REG_JOYRE;
				wait_write();
				u32 len = REG_JOYRE, a = 0, b = 0;
				if ((off & 3) || (len & 3) || off > (u32)gamesize || len > (u32)gamesize - off) len = 0;
				if (!off || rom_next < 0) transfer_start(UI_ROM, gamesize);   /* a new copy; the next part or a part read again goes on */
				REG_JOYTR = RANGE_FLAG | len;                  /* the GameCube writes once it has seen it: no old read counts */
				wait_write();
				REG_IME = 0;
				for (i = 0; i < len; i += 4) {
					u32 v = *(vu32 *)(0x08000000 + off + i);
					a += v; b += a;
					REG_JOYTR = v;
					transfer_wait(JOY_READ, off + i, gamesize);
				}
				REG_JOYTR = a;
				wait_read();
				REG_JOYTR = b;
				wait_read();
				REG_IME = ime;
				REG_JOYTR = 0;
				rom_next = off + len;
				if (!len || off + len >= (u32)gamesize) { rom_next = -1; transfer_done(); }
			} else if (cmd == 2) {                             /* read the save */
				rom_next = -1;
				transfer_start(UI_SAVE_OUT, savesize);
				REG_IME = 0;
				get_save(savesize);
				REG_IME = ime;
				REG_JOYTR = savesize;
				wait_write();
				for (i = 0; i < savesize; i += 4) {
					REG_JOYTR = *(vu32 *)(save_data + i);
					transfer_wait(JOY_READ, i, savesize);
				}
				REG_JOYTR = 0;
				transfer_done();
			} else if (cmd == 3 || cmd == 4) {                 /* write or clear the save */
				rom_next = -1;
				transfer_start(cmd == 3 ? UI_SAVE_IN : UI_SAVE_CLEAR, savesize);
				REG_JOYTR = savesize;
				if (cmd == 3) {
					for (i = 0; i < savesize; i += 4) {
						transfer_wait(JOY_WRITE, i, savesize);
						*(vu32 *)(save_data + i) = REG_JOYRE;
					}
				} else memset(save_data, 0, savesize);
				REG_IME = 0;
				put_save(savesize);
				REG_IME = ime;
				REG_JOYTR = 0;
				wait_write();
				transfer_done();
			} else if (cmd == 6) {                             /* the size of an EEPROM whose data does not show it */
				wait_write();
				u32 sz = REG_JOYRE;
				if (save_unclear && (sz == 0x200 || sz == 0x2000)) savesize = sz;
			}
			REG_JOYTR = 0;
		} else if (REG_HS_CTRL & JOY_WRITE) {
			REG_HS_CTRL |= JOY_RW;
			if (REG_JOYRE == 5) {                              /* the BIOS, 16 KB */
				u32 ime = REG_IME;
				rom_next = -1;
				transfer_start(UI_BIOS, 0x4000);
				REG_IME = 0;
				for (i = 0; i < 0x4000; i += 4) {
					REG_JOYTR = bios_word(i);
					transfer_wait(JOY_READ, i, 0x4000);
				}
				REG_IME = ime;
				REG_JOYTR = 0;
				transfer_done();
			}
			REG_JOYTR = 0;
		} else {                                           /* idle: the cartridge slot is checked about once a second */
			if (REG_VCOUNT >= 160) {
				if (!in_vblank) {
					in_vblank = 1;
					if (completed && !--completed) ui_footer(VRAM, UI_IDLE, shown);
					if (++frames >= TICK_FRAMES) { frames = 0; tick(); }
				}
			} else in_vblank = 0;
		}
	}
}
