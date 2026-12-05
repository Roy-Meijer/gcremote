/* FAT32 and exFAT formatters working on raw sectors (see format.c). */
#ifndef GCREMOTE_FORMAT_H
#define GCREMOTE_FORMAT_H
#include <gctypes.h>

typedef struct {
	void *ctx;
	int (*write)(void *ctx, u32 sector, u32 count, const void *buf);   /* nonzero = ok */
	int (*flush)(void *ctx);                                           /* may be NULL */
	void (*progress)(void *ctx, u32 sector);                           /* may be NULL */
} fmt_disk;

typedef struct {
	u32 part_start, part_size;
	u32 sec_per_clus, fat_size, reserved, clusters, data_start;
} fmt_plan;

/* NULL and a filled plan, or a reason the size cannot take FAT32. */
const char *fat32_plan(u32 total_sectors, fmt_plan *plan);

/* Formats the whole card. buf: 64 sectors (32 KB), 32-byte aligned. 0 = done; else *why says why. */
int fat32_format(const fmt_disk *d, u32 total_sectors, const char *label, u32 volume_id, u8 *buf, const char **why);

/* The same for exFAT: in the plan, reserved is the FAT offset in the volume and fat_size the FAT length. */
const char *exfat_plan(u32 total_sectors, fmt_plan *plan);
int exfat_format(const fmt_disk *d, u32 total_sectors, const char *label, u32 volume_id, u8 *buf, const char **why);

#endif
