/* gbplink.h - the GBA inside a Game Boy Player (console: gbplink.c, Linux tests: tests/fakegba.c).
 * Results like gbalink.h: 0 done, 1 no cartridge or a different one, -1 no answer. */
#ifndef GBPLINK_H
#define GBPLINK_H
#include <gctypes.h>

extern char gbpl_note[96];                                         /* why the last try failed */
void gbp_dma(int write, u32 reg, u8 *buf);                         /* one 32-byte register block */
int gbpl_find(void);                                               /* 0: our program runs in the Player's GBA */
int gbpl_info(u8 *hdr, s32 *romsize, u32 *savesize);
int gbpl_dump_begin(const u8 *hdr);
int gbpl_dump_next(u8 *buf, u32 n);
int gbpl_save_read(const u8 *hdr, u8 *buf, u32 size);
int gbpl_save_write(const u8 *hdr, const u8 *buf, u32 size);   /* buf NULL clears the save */
int gbpl_bios(u8 *buf);
void gbpl_stop(void);                                             /* before another program starts */
#endif
