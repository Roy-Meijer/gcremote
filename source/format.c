/*
 * format.c - write a fresh FAT32 file system to an SD card, sector by sector.
 * Same layout as the SD association's formatter: one 0x0C partition, 4 MB aligned.
 */
#include <string.h>
#include <stdio.h>
#include "format.h"

#define SECTOR        512
#define RESERVED      32
#define NUM_FATS      2
#define MIN_CLUSTERS  65525u      /* below this it is not FAT32 by definition */
#define CHUNK         64          /* sectors written per call */

static void put16(u8 *p, unsigned v) { p[0] = v; p[1] = v >> 8; }
static void put32(u8 *p, u32 v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static int write_zeros(const fmt_disk *d, u32 first, u32 count, u8 *buf)
{
	memset(buf, 0, CHUNK * SECTOR);
	while (count) {
		u32 n = count > CHUNK ? CHUNK : count;
		if (!d->write(d->ctx, first, n, buf)) return -1;
		first += n;
		count -= n;
		if (d->progress) d->progress(d->ctx, first);
	}
	return 0;
}

/* Pick the geometry. Returns 0, or a reason the card cannot be formatted. */
const char *fat32_plan(u32 total, fmt_plan *p)
{
	memset(p, 0, sizeof(*p));
	if (total < 128 * 1024) return "card is too small for FAT32 (under 64 MB)";
	p->part_start = total >= 4u * 1024 * 1024 ? 8192 : 2048;      /* cards of 2 GB and up: 4 MB alignment */
	p->part_size = total - p->part_start;

	/* biggest cluster up to 32 KB that still leaves enough clusters for FAT32:
	 * big clusters make the GameCube's slow card interface faster */
	for (u32 spc = 64; spc >= 1; spc >>= 1) {
		u32 rsv = RESERVED, fatsz = 0;
		for (int pass = 0; pass < 4; pass++) {
			u32 tmp1 = p->part_size - rsv;
			u32 tmp2 = (256 * spc + NUM_FATS) / 2;
			fatsz = (tmp1 + tmp2 - 1) / tmp2;                     /* Microsoft's FAT size formula */
			/* grow the reserved area so the data area starts on a cluster boundary of the card */
			u32 end = p->part_start + RESERVED + NUM_FATS * fatsz;
			rsv = RESERVED + (spc - end % spc) % spc;
		}
		u32 data = p->part_size - rsv - NUM_FATS * fatsz;
		u32 clusters = data / spc;
		if (clusters >= MIN_CLUSTERS + 16 && clusters <= 0x0FFFFFF5) {
			p->sec_per_clus = spc;
			p->fat_size = fatsz;
			p->reserved = rsv;
			p->clusters = clusters;
			p->data_start = p->part_start + rsv + NUM_FATS * fatsz;
			if (p->data_start % spc) continue;                    /* could not align: try smaller clusters */
			return NULL;
		}
	}
	return "no FAT32 layout fits this card size";
}

int fat32_format(const fmt_disk *d, u32 total, const char *label, u32 volume_id, u8 *buf, const char **why)
{
	fmt_plan p;
	const char *reason = fat32_plan(total, &p);
	if (reason) { *why = reason; return -1; }
	*why = "write error";

	/* 1. MBR */
	memset(buf, 0, SECTOR);
	u8 *e = buf + 446;
	e[0] = 0x00;                       /* not bootable */
	e[1] = 0xFE; e[2] = 0xFF; e[3] = 0xFF;   /* CHS "use LBA" */
	e[4] = 0x0C;                       /* FAT32 with LBA */
	e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;
	put32(e + 8, p.part_start);
	put32(e + 12, p.part_size);
	buf[510] = 0x55; buf[511] = 0xAA;
	if (!d->write(d->ctx, 0, 1, buf)) return -1;

	/* 2. wipe the gap and the start of the old layout, so old boot sectors cannot confuse anything */
	if (write_zeros(d, 1, p.part_start - 1, buf)) return -1;

	/* 3. reserved area: zero it, then boot sectors and FSInfo (main and backup) */
	if (write_zeros(d, p.part_start, p.reserved, buf)) return -1;
	for (int copy = 0; copy < 2; copy++) {
		u32 base = p.part_start + (copy ? 6 : 0);
		memset(buf, 0, SECTOR);
		buf[0] = 0xEB; buf[1] = 0x58; buf[2] = 0x90;
		memcpy(buf + 3, "MSWIN4.1", 8);
		put16(buf + 11, SECTOR);
		buf[13] = p.sec_per_clus;
		put16(buf + 14, p.reserved);
		buf[16] = NUM_FATS;
		put16(buf + 17, 0);                /* root entries: 0 on FAT32 */
		put16(buf + 19, 0);                /* total sectors 16: 0 */
		buf[21] = 0xF8;                    /* media: fixed disk */
		put16(buf + 22, 0);                /* FAT size 16: 0 */
		put16(buf + 24, 63);               /* sectors per track */
		put16(buf + 26, 255);              /* heads */
		put32(buf + 28, p.part_start);     /* hidden sectors */
		put32(buf + 32, p.part_size);
		put32(buf + 36, p.fat_size);
		put16(buf + 40, 0);                /* flags: FATs mirrored */
		put16(buf + 42, 0);                /* version 0.0 */
		put32(buf + 44, 2);                /* root directory cluster */
		put16(buf + 48, 1);                /* FSInfo sector */
		put16(buf + 50, 6);                /* backup boot sector */
		buf[64] = 0x80;                    /* drive number */
		buf[66] = 0x29;                    /* extended boot signature */
		put32(buf + 67, volume_id);
		char lab[11];
		memset(lab, ' ', 11);
		for (int i = 0; i < 11 && label && label[i]; i++) lab[i] = label[i];
		memcpy(buf + 71, lab, 11);
		memcpy(buf + 82, "FAT32   ", 8);
		buf[510] = 0x55; buf[511] = 0xAA;
		if (!d->write(d->ctx, base, 1, buf)) return -1;

		memset(buf, 0, SECTOR);
		put32(buf + 0, 0x41615252);
		put32(buf + 484, 0x61417272);
		put32(buf + 488, p.clusters - 1);  /* free clusters: all but the root directory */
		put32(buf + 492, 3);               /* next free cluster hint */
		put32(buf + 508, 0xAA550000);
		if (!d->write(d->ctx, base + 1, 1, buf)) return -1;
	}

	/* 4. both FATs: zero, then the first three entries (media, end mark, root directory chain end) */
	u32 fat0 = p.part_start + p.reserved;
	if (write_zeros(d, fat0, NUM_FATS * p.fat_size, buf)) return -1;
	memset(buf, 0, SECTOR);
	put32(buf + 0, 0x0FFFFFF8);
	put32(buf + 4, 0x0FFFFFFF);
	put32(buf + 8, 0x0FFFFFFF);
	for (int f = 0; f < NUM_FATS; f++)
		if (!d->write(d->ctx, fat0 + f * p.fat_size, 1, buf)) return -1;

	/* 5. root directory (cluster 2): empty, except the volume label */
	if (write_zeros(d, p.data_start, p.sec_per_clus, buf)) return -1;
	memset(buf, 0, SECTOR);
	char lab[11];
	memset(lab, ' ', 11);
	for (int i = 0; i < 11 && label && label[i]; i++) lab[i] = label[i];
	memcpy(buf, lab, 11);
	buf[11] = 0x08;                        /* volume label entry */
	if (!d->write(d->ctx, p.data_start, 1, buf)) return -1;

	if (d->flush && !d->flush(d->ctx)) return -1;
	*why = NULL;
	return 0;
}
