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
	if (total < 128 * 1024) return "SD card is too small for FAT32 (under 64 MiB)";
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
	return "no FAT32 layout fits this SD card size";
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

/* ---------- exFAT (Microsoft's exFAT specification) ---------- */

#define EX_FAT_OFFSET 2048        /* sectors from the volume start to the FAT: 1 MB, a flash erase boundary */

/* Cluster size as Windows picks it: 4 KB up to 256 MB, 32 KB up to 32 GB, 128 KB above. */
const char *exfat_plan(u32 total, fmt_plan *p)
{
	memset(p, 0, sizeof(*p));
	if (total < 32768) return "SD card is too small for exFAT (under 16 MiB)";
	p->part_start = total >= 4u * 1024 * 1024 ? 8192 : 2048;
	p->part_size = total - p->part_start;
	u32 spc = p->part_size <= 524288 ? 8 : p->part_size <= 67108864 ? 64 : 256;
	u32 heap = EX_FAT_OFFSET, fat = 0, clusters = 0;
	for (int pass = 0; pass < 4; pass++) {
		clusters = (p->part_size - heap) / spc;
		fat = ((clusters + 2) * 4 + SECTOR - 1) / SECTOR;
		fat = (fat + spc - 1) / spc * spc;                         /* the cluster heap starts on a cluster boundary */
		heap = EX_FAT_OFFSET + fat;
	}
	clusters = (p->part_size - heap) / spc;
	if (clusters < 16) return "no exFAT layout fits this SD card size";
	p->sec_per_clus = spc;
	p->reserved = EX_FAT_OFFSET;                                   /* FatOffset */
	p->fat_size = fat;                                             /* FatLength */
	p->clusters = clusters;
	p->data_start = p->part_start + heap;                          /* ClusterHeapOffset, from the start of the card */
	return NULL;
}

static u32 ex_sum(u32 sum, const u8 *p, u32 n, int boot)
{
	for (u32 i = 0; i < n; i++) {
		if (boot && (i == 106 || i == 107 || i == 112)) continue;  /* VolumeFlags and PercentInUse do not count */
		sum = ((sum & 1) ? 0x80000000u : 0) + (sum >> 1) + p[i];
	}
	return sum;
}

/* Upper case of the letters a file name is likely to have: ASCII, Latin-1, Latin Extended-A, Greek, Cyrillic,
 * full width. Everything else is its own upper case. Any table is valid; this one decides which names count as the same. */
static unsigned ex_upper(unsigned c)
{
	if ((c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7)) return c - 32;
	if (c == 0xFF) return 0x178;
	if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177)) return c & ~1u;
	if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return c & 1 ? c : c - 1;
	if ((c >= 0x3B1 && c <= 0x3C1) || (c >= 0x3C3 && c <= 0x3C9)) return c - 32;
	if (c == 0x3C2) return 0x3A3;
	if (c >= 0x430 && c <= 0x44F) return c - 32;
	if (c >= 0x450 && c <= 0x45F) return c - 80;
	if (c >= 0xFF41 && c <= 0xFF5A) return c - 32;
	return c;
}

/* The up-case table, compressed: a run of characters that are their own upper case is 0xFFFF and the run length. */
static u32 ex_upcase(u8 *out)
{
	u32 n = 0;
	for (u32 c = 0; c <= 0xFFFF; ) {
		u32 up = ex_upper(c);
		if (up == c) {
			u32 run = 0;
			while (c + run <= 0xFFFF && run < 0xFFFF && ex_upper(c + run) == c + run) run++;
			put16(out + n, 0xFFFF); put16(out + n + 2, run); n += 4;
			c += run;
		} else {
			put16(out + n, up); n += 2;
			c++;
		}
	}
	return n;
}

int exfat_format(const fmt_disk *d, u32 total, const char *label, u32 volume_id, u8 *buf, const char **why)
{
	fmt_plan p;
	const char *reason = exfat_plan(total, &p);
	if (reason) { *why = reason; return -1; }
	*why = "write error";
	u32 spc = p.sec_per_clus, cbytes = spc * SECTOR;
	u32 bm_bytes = (p.clusters + 7) / 8;
	u32 bm_clus = (bm_bytes + cbytes - 1) / cbytes;
	static u8 up[4096];
	u32 up_bytes = ex_upcase(up);
	u32 up_sum = ex_sum(0, up, up_bytes, 0);
	u32 up_clus = (up_bytes + cbytes - 1) / cbytes;
	u32 up_first = 2 + bm_clus, root = up_first + up_clus, used = bm_clus + up_clus + 1;
	u32 vol = p.part_start, heap = p.data_start;
#define CLUSTER(c) (heap + ((c) - 2) * spc)

	/* 1. MBR: one partition of type 07 (exFAT and NTFS share it) */
	memset(buf, 0, SECTOR);
	u8 *e = buf + 446;
	e[1] = 0xFE; e[2] = 0xFF; e[3] = 0xFF;
	e[4] = 0x07;
	e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;
	put32(e + 8, p.part_start);
	put32(e + 12, p.part_size);
	buf[510] = 0x55; buf[511] = 0xAA;
	if (!d->write(d->ctx, 0, 1, buf)) return -1;

	/* 2. the gap, the boot regions and the FAT: zero, so nothing of the old layout is left */
	if (write_zeros(d, 1, heap - 1, buf)) return -1;

	/* 3. main and backup boot region: boot sector, 8 extended boot sectors, OEM, reserved, checksum */
	memset(buf, 0, 12 * SECTOR);
	buf[0] = 0xEB; buf[1] = 0x76; buf[2] = 0x90;
	memcpy(buf + 3, "EXFAT   ", 8);
	put32(buf + 64, p.part_start); put32(buf + 68, 0);            /* PartitionOffset */
	put32(buf + 72, p.part_size); put32(buf + 76, 0);             /* VolumeLength */
	put32(buf + 80, p.reserved);                                  /* FatOffset */
	put32(buf + 84, p.fat_size);                                  /* FatLength */
	put32(buf + 88, heap - vol);                                  /* ClusterHeapOffset */
	put32(buf + 92, p.clusters);                                  /* ClusterCount */
	put32(buf + 96, root);                                        /* FirstClusterOfRootDirectory */
	put32(buf + 100, volume_id);
	put16(buf + 104, 0x0100);                                     /* revision 1.00 */
	buf[108] = 9;                                                 /* 512-byte sectors */
	for (u32 s = spc; s > 1; s >>= 1) buf[109]++;                 /* SectorsPerClusterShift */
	buf[110] = 1;                                                 /* one FAT */
	buf[111] = 0x80;
	buf[112] = (u8)((u64)used * 100 / p.clusters);
	memset(buf + 120, 0xF4, 390);                                 /* boot code: halt */
	buf[510] = 0x55; buf[511] = 0xAA;
	for (int s = 1; s <= 8; s++) put32(buf + s * SECTOR + 508, 0xAA550000);
	u32 sum = ex_sum(0, buf, SECTOR, 1);
	sum = ex_sum(sum, buf + SECTOR, 10 * SECTOR, 0);
	for (int i = 0; i < SECTOR; i += 4) put32(buf + 11 * SECTOR + i, sum);
	if (!d->write(d->ctx, vol, 12, buf) || !d->write(d->ctx, vol + 12, 12, buf)) return -1;

	/* 4. FAT: media and end entries, then the chains of the bitmap, the up-case table and the root directory */
	memset(buf, 0, 64 * SECTOR);
	u32 fat_entries = 2 + used, fat_secs = (fat_entries * 4 + SECTOR - 1) / SECTOR;
	if (fat_secs > 64) { *why = "SD card too big for this formatter"; return -1; }
	put32(buf, 0xFFFFFFF8);
	put32(buf + 4, 0xFFFFFFFF);
	u32 starts[3] = { 2, up_first, root }, lens[3] = { bm_clus, up_clus, 1 };
	for (int k = 0; k < 3; k++)
		for (u32 i = 0; i < lens[k]; i++) put32(buf + 4 * (starts[k] + i), i + 1 < lens[k] ? starts[k] + i + 1 : 0xFFFFFFFF);
	if (!d->write(d->ctx, vol + p.reserved, fat_secs, buf)) return -1;

	/* 5. allocation bitmap: the clusters used above, everything else free */
	if (write_zeros(d, CLUSTER(2), bm_clus * spc, buf)) return -1;
	memset(buf, 0, SECTOR);
	for (u32 i = 0; i < used; i++) buf[i / 8] |= 1 << (i % 8);
	if (!d->write(d->ctx, CLUSTER(2), 1, buf)) return -1;

	/* 6. up-case table */
	if (write_zeros(d, CLUSTER(up_first), up_clus * spc, buf)) return -1;
	memset(buf, 0, (up_bytes + SECTOR - 1) / SECTOR * SECTOR);
	memcpy(buf, up, up_bytes);
	if (!d->write(d->ctx, CLUSTER(up_first), (up_bytes + SECTOR - 1) / SECTOR, buf)) return -1;

	/* 7. root directory: volume label, bitmap and up-case table entries */
	if (write_zeros(d, CLUSTER(root), spc, buf)) return -1;
	memset(buf, 0, SECTOR);
	buf[0] = 0x83;
	int len = 0;
	for (; len < 11 && label && label[len]; len++) put16(buf + 2 + 2 * len, (u8)label[len]);
	buf[1] = len;
	buf[32] = 0x81;
	put32(buf + 32 + 20, 2);
	put32(buf + 32 + 24, bm_bytes);
	buf[64] = 0x82;
	put32(buf + 64 + 4, up_sum);
	put32(buf + 64 + 20, up_first);
	put32(buf + 64 + 24, up_bytes);
	if (!d->write(d->ctx, CLUSTER(root), 1, buf)) return -1;
#undef CLUSTER

	if (d->flush && !d->flush(d->ctx)) return -1;
	*why = NULL;
	return 0;
}
