/*
 * GBA side of the link cable: sent by gcremote as a multiboot program.
 * Based on FIX94's GBA Link Cable Dumper (MIT, Copyright (C) 2016 FIX94); BIOS dump by Dark Fader.
 * Changes: no libgba, JOYSTAT flag 0x20 tells the GameCube it runs, sizes are measured once per cartridge.
 */
#include "gba.h"
#include "libsave.h"

#define REG_WAITCNT (*(vu16 *)(REG_BASE + 0x204))
#define JOY_WRITE 2              /* the GameCube wrote JOYRE */
#define JOY_READ  4              /* the GameCube read JOYTR */
#define JOY_RW    6

u8 save_data[0x20000] __attribute__((section(".sbss")));

static s32 game_size(void)
{
	if (*(vu32 *)0x08000004 != 0x51AEFF24) return -1;      /* no cartridge (Nintendo logo missing) */
	s32 i;
	for (i = 1 << 20; i < 1 << 25; i <<= 1) {
		vu16 *rom = (vu16 *)(0x08000000 + i);
		int end = 1;
		for (int j = 0; j < 0x1000; j++) if (rom[j] != j) { end = 0; break; }
		if (end) break;                                    /* open bus past the end reads as the address */
	}
	return i;
}

static void wait_write(void) { while (!(REG_HS_CTRL & JOY_WRITE)); REG_HS_CTRL |= JOY_RW; }
static void wait_read(void) { while (!(REG_HS_CTRL & JOY_READ)); REG_HS_CTRL |= JOY_RW; }

static void get_save(u32 size)
{
	switch (size) {
	case 0x200: GetSave_EEPROM_512B(save_data); break;
	case 0x2000: GetSave_EEPROM_8KB(save_data); break;
	case 0x8000: GetSave_SRAM_32KB(save_data); break;
	case 0x10000: GetSave_FLASH_64KB(save_data); break;
	case 0x20000: GetSave_FLASH_128KB(save_data); break;
	}
}

static void put_save(u32 size)
{
	switch (size) {
	case 0x200: PutSave_EEPROM_512B(save_data); break;
	case 0x2000: PutSave_EEPROM_8KB(save_data); break;
	case 0x8000: PutSave_SRAM_32KB(save_data); break;
	case 0x10000: PutSave_FLASH_64KB(save_data); break;
	case 0x20000: PutSave_FLASH_128KB(save_data); break;
	}
}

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
					/* the lower bits are inaccurate, so each byte is read on its own */
					u32 a = MidiKey2Freq((const void *)(i - 4), 180 - 12, 0) * 2;
					u32 b = MidiKey2Freq((const void *)(i - 3), 180 - 12, 0) * 2;
					u32 c = MidiKey2Freq((const void *)(i - 2), 180 - 12, 0) * 2;
					u32 d = MidiKey2Freq((const void *)(i - 1), 180 - 12, 0) * 2;
					REG_JOYTR = (a >> 24 << 24) | (d >> 24 << 16) | (c >> 24 << 8) | (b >> 24);
					wait_read();
				}
				REG_IME = ime;
			}
			REG_JOYTR = 0;
		}
	}
}
