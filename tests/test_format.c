/* Formats disk images of several sizes with format.c, for fsck.fat or fsck.exfat to check. usage: test_format <image> <sectors> [exfat] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "format.h"
static int wr(void *ctx, u32 sec, u32 n, const void *buf) { return pwrite(*(int *)ctx, buf, n * 512, (off_t)sec * 512) == (ssize_t)n * 512; }
int main(int argc, char **argv) {
	int fd = open(argv[1], O_RDWR | O_CREAT, 0644);
	u32 total = strtoul(argv[2], 0, 0);
	if (ftruncate(fd, (off_t)total * 512)) return 2;
	static u8 buf[64 * 512] __attribute__((aligned(32)));
	fmt_disk d = { &fd, wr, NULL, NULL };
	fmt_plan p;
	int ex = argc > 3 && !strcmp(argv[3], "exfat");
	const char *why = ex ? exfat_plan(total, &p) : fat32_plan(total, &p);
	if (why) { printf("plan: %s\n", why); return 3; }
	printf("plan: start %u size %u spc %u fat %u clusters %u data %u\n", p.part_start, p.part_size, p.sec_per_clus, p.fat_size, p.clusters, p.data_start);
	if ((ex ? exfat_format : fat32_format)(&d, total, "GAMECUBE", 0x12345678, buf, &why)) { printf("format failed: %s\n", why); return 1; }
	close(fd);
	return 0;
}
