/* Host-test shim: the part of libogc2's memory card API gcremote uses (see fakecard.c). */
#ifndef SHIM_CARD_H
#define SHIM_CARD_H
#include <stdbool.h>
#include "../gctypes.h"
#define CARD_WORKAREA        (5 * 8 * 1024)
#define CARD_READSIZE        512
#define CARD_FILENAMELEN     32
#define CARD_MAXICONS        8
#define CARD_ERROR_READY      0
#define CARD_ERROR_BUSY      -1
#define CARD_ERROR_WRONGDEVICE -2
#define CARD_ERROR_NOCARD    -3
#define CARD_ERROR_NOFILE    -4
#define CARD_ERROR_IOERROR   -5
#define CARD_ERROR_BROKEN    -6
#define CARD_ERROR_EXIST     -7
#define CARD_ERROR_NOENT     -8
#define CARD_ERROR_INSSPACE  -9
#define CARD_ERROR_NOPERM    -10
#define CARD_ERROR_LIMIT     -11
#define CARD_ERROR_NAMETOOLONG -12
#define CARD_ERROR_ENCODING  -13
typedef void (*cardcallback)(s32 chn, s32 result);
typedef struct _card_file { s32 chn; s32 filenum; s32 offset; s32 len; u16 iblock; } card_file;
typedef struct _card_dir { s32 chn; u32 fileno; u32 filelen; u8 permissions; char filename[CARD_FILENAMELEN]; u8 gamecode[4]; u8 company[2]; bool showall; } card_dir;
typedef struct _card_stat {
	char filename[CARD_FILENAMELEN]; u32 len; u32 time; u8 gamecode[4]; u8 company[2]; u8 banner_fmt;
	u32 icon_addr; u16 icon_fmt; u16 iconfmt[CARD_MAXICONS]; u16 icon_speed; u16 iconspeed[CARD_MAXICONS];
	u32 comment_addr; u32 offset_banner; u32 offset_banner_tlut; u32 offset_icon[CARD_MAXICONS];
	u32 offset_icon_tlut[CARD_MAXICONS]; u32 offset_data;
} card_stat;
s32 CARD_Init(const char *gamecode, const char *company);
s32 CARD_SetGamecode(const char *gamecode);
s32 CARD_SetCompany(const char *company);
s32 CARD_Probe(s32 chn);
s32 CARD_ProbeEx(s32 chn, s32 *mem_size, s32 *sector_size);
s32 CARD_Mount(s32 chn, void *workarea, cardcallback detach_cb);
s32 CARD_Unmount(s32 chn);
s32 CARD_FindFirst(s32 chn, card_dir *dir, bool showall);
s32 CARD_FindNext(card_dir *dir);
s32 CARD_GetStatus(s32 chn, s32 fileno, card_stat *stats);
s32 CARD_SetStatus(s32 chn, s32 fileno, card_stat *stats);
s32 CARD_GetAttributes(s32 chn, s32 fileno, u8 *attr);
s32 CARD_SetAttributes(s32 chn, s32 fileno, u8 attr);
s32 CARD_OpenEntry(s32 chn, card_dir *entry, card_file *file);
s32 CARD_Read(card_file *file, void *buffer, u32 len, u32 offset);
s32 CARD_Write(card_file *file, const void *buffer, u32 len, u32 offset);
s32 CARD_Close(card_file *file);
s32 CARD_CreateEntry(s32 chn, card_dir *direntry, card_file *file);
s32 CARD_DeleteEntry(s32 chn, card_dir *dir_entry);
#endif
