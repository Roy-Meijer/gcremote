/* gbalink.h - a GBA on the link cable (console: gbalink.c, Linux tests: tests/fakegba.c).
 * Results: 0 done, 1 no cartridge or a different one, -1 the GBA did not answer, 2 (gbal_info only) the GBA is reading a
 * newly seen cartridge: nothing changed yet, ask again later. The payload watches the slot all the time (gba/watch.h), so a
 * cartridge put in or taken out at any moment shows up as 0 / 1 in a later gbal_info. */
#ifndef GBALINK_H
#define GBALINK_H
#include <gctypes.h>

int gbal_find(void);                                              /* channel of a GBA running the payload (sent if needed), or -1 */
int gbal_info(int chn, u8 *hdr, s32 *romsize, u32 *savesize);    /* hdr: 0xC0 bytes */
int gbal_dump_begin(int chn, const u8 *hdr);                      /* then the whole ROM with gbal_dump_next */
int gbal_dump_next(int chn, u8 *buf, u32 n);
int gbal_save_read(int chn, const u8 *hdr, u8 *buf, u32 size);
int gbal_save_write(int chn, const u8 *hdr, const u8 *buf, u32 size);   /* buf NULL clears the save */
int gbal_bios(int chn, u8 *buf);                                  /* 16 KB */
#endif
