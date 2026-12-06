/* cart.c: cartridge ROM size, save type, save data and BIOS words */
#ifndef CART_H
#define CART_H
#include "gba.h"
#include "libsave.h"
#include "../source/gbpsio.h"
#define REG_WAITCNT (*(vu16 *)(REG_BASE + 0x204))
extern u8 save_data[0x20000];
s32 game_size(void);
u32 save_size(s32 gamesize, int *unclear);
void get_save(u32 size);
void put_save(u32 size);
u32 bios_word(u32 i);
#endif
