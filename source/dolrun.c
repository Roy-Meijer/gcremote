/*
 * run_dol: starts a DOL held in memory. The final memory content (sections, with the bss as
 * zeros) is built in 32-byte aligned blocks and put in ARAM; a small routine in low memory
 * (dolrun_stub.S) copies it into place after the system is shut down and jumps to it.
 * argv follows devkitPro's convention: "_arg" at entry + 4, the argv block at entry + 8.
 */
#include <gccore.h>
#include <string.h>
#include <stdlib.h>
#include <malloc.h>
#include <ogc/aram.h>
#include "dolrun.h"

#define NSEC        18
#define STUB_ADDR   0x80001800
#define TABLE       ((volatile u32 *)0x80002800)
#define CMDLINE     ((char *)0x80002A00)
#define ARAM_FIRST  0x10000
#define ARGV_MAGIC  0x5f617267
#define MAX_BLOCKS  24

extern u8 dolrun_stub_start[], dolrun_stub_end[];
void __lwp_thread_stopmultitasking(void (*exitfunc)());

typedef struct { u32 start, end; } span;

static u32 be32(const u8 *p) { return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static int cmp_span(const void *a, const void *b)
{
	const span *x = a, *y = b;
	return x->start < y->start ? -1 : x->start > y->start;
}

int run_dol(unsigned char *dol, unsigned int len, const char *path)
{
	if (dol_check(dol, len)) return 0;
	u32 entry = be32(dol + 4 * (3 * NSEC + 2));
	u32 bss = be32(dol + 4 * 3 * NSEC), bss_len = be32(dol + 4 * (3 * NSEC + 1));

	/* argv[0]: the command line lives in low memory, which the copy does not touch */
	int clen = 0;
	if (path && strlen(path) < 240) {
		clen = strlen(path) + 1;
		memcpy(CMDLINE, path, clen);
		CMDLINE[clen] = 0;
		DCFlushRange(CMDLINE, 256);
	}

	/* the memory the program occupies, rounded to 32 bytes and merged */
	span s[NSEC + 1];
	int n = 0;
	for (int i = 0; i < NSEC; i++) {
		u32 adr = be32(dol + 4 * (NSEC + i)), sz = be32(dol + 4 * (2 * NSEC + i));
		if (be32(dol + 4 * i) && sz) { s[n].start = adr & ~31; s[n].end = (adr + sz + 31) & ~31; n++; }
	}
	if (bss_len && bss >= 0x80003100 && bss + bss_len <= 0x81700000) { s[n].start = bss & ~31; s[n].end = (bss + bss_len + 31) & ~31; n++; }
	qsort(s, n, sizeof(span), cmp_span);
	int m = 0;
	for (int i = 0; i < n; i++) {
		if (m && s[i].start <= s[m - 1].end) { if (s[i].end > s[m - 1].end) s[m - 1].end = s[i].end; }
		else s[m++] = s[i];
	}
	if (m > MAX_BLOCKS) return 0;

	/* not AR_Init: its probe for expansion ARAM writes into a Game Boy Player's registers.
	 * Only the internal 16 MB is used, set up the way the Player's own software does. */
	while (!(*(vu16 *)0xCC005016 & 1));
	*(vu16 *)0xCC005012 = 0x43;
	u32 aram = ARAM_FIRST;
	for (int b = 0; b < m; b++) {
		u32 blen = s[b].end - s[b].start;
		if (aram + blen > 0x1000000) return 0;
		u8 *buf = memalign(32, blen);
		if (!buf) return 0;
		memset(buf, 0, blen);
		for (int i = 0; i < NSEC; i++) {
			u32 off = be32(dol + 4 * i), adr = be32(dol + 4 * (NSEC + i)), sz = be32(dol + 4 * (2 * NSEC + i));
			if (off && sz && adr >= s[b].start && adr + sz <= s[b].end) memcpy(buf + (adr - s[b].start), dol + off, sz);
		}
		if (clen && entry >= s[b].start && entry + 32 <= s[b].end && be32(buf + (entry - s[b].start) + 4) == ARGV_MAGIC) {
			u32 *a = (u32 *)(buf + (entry - s[b].start) + 8);        /* argvMagic, commandLine, length, argc, argv, endARGV */
			a[0] = ARGV_MAGIC; a[1] = (u32)CMDLINE; a[2] = clen + 1; a[3] = 0; a[4] = 0; a[5] = 0;
		}
		DCFlushRange(buf, blen);
		AR_StartDMA(AR_MRAMTOARAM, (u32)buf, aram, blen);
		while (AR_GetDMAStatus());
		free(buf);
		TABLE[2 + 3 * b] = s[b].start;
		TABLE[3 + 3 * b] = aram;
		TABLE[4 + 3 * b] = blen;
		aram += blen;
	}
	TABLE[0] = entry;
	TABLE[1] = m;
	DCFlushRange((void *)TABLE, 512);

	u32 stub_len = dolrun_stub_end - dolrun_stub_start;
	memcpy((void *)STUB_ADDR, dolrun_stub_start, stub_len);
	DCFlushRange((void *)STUB_ADDR, stub_len);
	ICInvalidateRange((void *)STUB_ADDR, stub_len);

	SYS_ResetSystem(SYS_SHUTDOWN, 0, 0);
	__lwp_thread_stopmultitasking((void (*)())STUB_ADDR);
	return 0;
}
