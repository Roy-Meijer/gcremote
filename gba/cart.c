/* Cartridge access shared by both GBA programs (link cable: main.c, Game Boy Player: sio.c). */
#include "cart.h"

u8 save_data[0x20000] __attribute__((section(".sbss")));

s32 game_size(void)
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

/* the save size; *unclear: an EEPROM whose data does not show whether it holds 512 bytes or 8 KiB (SAVE_SIZE_UNCLEAR):
 * SaveSize says 512 bytes only then */
u32 save_size(s32 gamesize, int *unclear)
{
	u32 s = gamesize < 0 ? 0 : SaveSize(save_data, gamesize);
	*unclear = s == 0x200;
	return s;
}

void get_save(u32 size)
{
	switch (size) {
	case 0x200: GetSave_EEPROM_512B(save_data); break;
	case 0x2000: GetSave_EEPROM_8KB(save_data); break;
	case 0x8000: GetSave_SRAM_32KB(save_data); break;
	case 0x10000: GetSave_FLASH_64KB(save_data); break;
	case 0x20000: GetSave_FLASH_128KB(save_data); break;
	}
}

void put_save(u32 size)
{
	switch (size) {
	case 0x200: PutSave_EEPROM_512B(save_data); break;
	case 0x2000: PutSave_EEPROM_8KB(save_data); break;
	case 0x8000: PutSave_SRAM_32KB(save_data); break;
	case 0x10000: PutSave_FLASH_64KB(save_data); break;
	case 0x20000: PutSave_FLASH_128KB(save_data); break;
	}
}


/* one BIOS word; the lower bits are inaccurate, so each byte is read on its own */
u32 bios_word(u32 i)
{
	u32 a = MidiKey2Freq((const void *)(i - 4), 180 - 12, 0) * 2;
	u32 b = MidiKey2Freq((const void *)(i - 3), 180 - 12, 0) * 2;
	u32 c = MidiKey2Freq((const void *)(i - 2), 180 - 12, 0) * 2;
	u32 d = MidiKey2Freq((const void *)(i - 1), 180 - 12, 0) * 2;
	return (a >> 24 << 24) | (d >> 24 << 16) | (c >> 24 << 8) | (b >> 24);
}
