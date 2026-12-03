/*
 * GBA side of the link cable: sent by gcremote as a multiboot program.
 * Based on FIX94's GBA Link Cable Dumper (MIT, Copyright (C) 2016 FIX94); BIOS dump by Dark Fader.
 * Changes: no libgba, JOYSTAT flag 0x20 tells the GameCube it runs, sizes are measured once per cartridge.
 */
#include "cart.h"

#define JOY_WRITE 2              /* the GameCube wrote JOYRE */
#define JOY_READ  4              /* the GameCube read JOYTR */
#define JOY_RW    6

static void wait_write(void) { while (!(REG_HS_CTRL & JOY_WRITE)); REG_HS_CTRL |= JOY_RW; }
static void wait_read(void) { while (!(REG_HS_CTRL & JOY_READ)); REG_HS_CTRL |= JOY_RW; }

int main(void)
{
	u32 i, known = 0;
	s32 gamesize = -1;
	u32 savesize = 0;
	u8 header[0x20];
	REG_DISPCNT = 0x0403;                                  /* mode 3: a green screen says it runs */
	for (i = 0; i < 240 * 160; i++) VRAM[i] = 0x03E0;
	REG_JOYTR = 0;
	REG_JOYSTAT = 0x20;
	REG_SNDSTAT = 0;
	REG_SNDBIAS = 0;
	REG_WAITCNT = 0x0317;                                  /* wait states for EEPROM access */
	REG_HS_CTRL |= JOY_RW;
	for (;;) {
		if (REG_HS_CTRL & JOY_READ) {
			REG_HS_CTRL |= JOY_RW;
			/* measuring the save type scans the whole ROM: only again when the cartridge changed */
			if (!known || memcmp(header, (const void *)0x080000A0, sizeof(header))) {
				gamesize = game_size();
				savesize = SaveSize(save_data, gamesize);
				memcpy(header, (const void *)0x080000A0, sizeof(header));
				known = 1;
			}
			REG_JOYTR = gamesize;
			wait_write();
			REG_JOYTR = savesize;
			wait_write();
			if (gamesize == -1) { known = 0; REG_JOYTR = 0; continue; }
			for (i = 0; i < 0xC0; i += 4) {
				REG_JOYTR = *(vu32 *)(0x08000000 + i);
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
		}
	}
}
