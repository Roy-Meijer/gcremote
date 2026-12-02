/****************************************************************************
* SideStep DOL Loading
*
* This module runs a DOL file from Auxilliary RAM. This removes any memory
* issues which might occur - and also means you can easily overwrite yourself!
*
* softdev March 2007
*
* Taken from Swiss (cube/swiss/source/aram/sidestep.c and ssaram.c, GPLv2+),
* reduced to plain DOL loading; the boot stub is a stand-alone asm block.
***************************************************************************/
#include <gccore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <ogc/lwp_threads.h>
#include <ogc/machine/processor.h>
#include "sidestep.h"

#define ARAMSTART  0x8000
#define ARAM_READ  1
#define ARAM_WRITE 0

#define DOLHDRLENGTH   256
#define MAXTEXTSECTION 7
#define MAXDATASECTION 11

typedef struct {
	unsigned int textOffset[MAXTEXTSECTION];
	unsigned int dataOffset[MAXDATASECTION];

	unsigned int textAddress[MAXTEXTSECTION];
	unsigned int dataAddress[MAXDATASECTION];

	unsigned int textLength[MAXTEXTSECTION];
	unsigned int dataLength[MAXDATASECTION];

	unsigned int bssAddress;
	unsigned int bssLength;

	unsigned int entryPoint;
	unsigned int unused[MAXTEXTSECTION];
} DOLHEADER;

static u32 minaddress = 0;
static u32 maxaddress = 0;
static u32 _entrypoint, _dst, _src, _len;

typedef int (*BOOTSTUB) (u32 entrypoint, u32 dst, u32 src, int len, u32 invlen, u32 invaddress, u32 zerolen, u32 zeroaddress);

/*--- Auxilliary RAM Support ----------------------------------------------*/

static u8 aramfix[2048] ATTRIBUTE_ALIGN(32);

static void ARAMFetch(unsigned char *dst, char *src, int len)
{
	DCInvalidateRange(dst, len);
	AR_StartDMA(ARAM_READ, (u32) dst, (u32) src, len);
	while (AR_GetDMAStatus());
}

/* Fixes up misaligned segments: the IPL wants 32-byte aligned sections and lengths,
 * but most homebrew DOLs do not follow that. */
static void ARAMPut(unsigned char *src, char *dst, int len)
{
	u32 misalignaddress;
	u32 misalignedbytes;
	u32 misalignedbytestodo;
	int i, block;
	int offset = 0;

	/*** Check destination alignment ***/
	if ((u32) dst & 0x1f)
	{
		/*** Retrieve previous 32 byte section ***/
		misalignaddress = ((u32) dst & ~0x1f);
		misalignedbytestodo = 32 - ((u32) dst & 0x1f);
		misalignedbytes = ((u32) dst & 0x1f);
		ARAMFetch(aramfix, (char *) misalignaddress, 32);

		/*** Update from source ***/
		memcpy(aramfix + misalignedbytes, src, misalignedbytestodo);

		/*** Put it back ***/
		DCFlushRange(aramfix, 32);
		AR_StartDMA(ARAM_WRITE, (u32) aramfix, (u32) dst & ~0x1f, 32);
		while (AR_GetDMAStatus());

		src += misalignedbytestodo;
		len -= misalignedbytestodo;
		dst = (char *) (((u32) dst & ~0x1f) + 32);
	}

	/*** Move 2k blocks - saves aligning source buffer ***/
	block = (len >> 11);
	for (i = 0; i < block; i++)
	{
		memcpy(aramfix, src + offset, 2048);
		DCFlushRange(aramfix, 2048);
		AR_StartDMA(ARAM_WRITE, (u32) aramfix, (u32) dst + offset, 2048);
		while (AR_GetDMAStatus());
		offset += 2048;
	}

	/*** Clean up remainder ***/
	len &= 0x7ff;
	if (len)
	{
		block = len & 0x1f;		/*** Is length aligned ? ***/
		memcpy(aramfix, src + offset, len & ~0x1f);
		DCFlushRange(aramfix, len & ~0x1f);
		AR_StartDMA(ARAM_WRITE, (u32) aramfix, (u32) dst + offset, len & ~0x1f);
		while (AR_GetDMAStatus());

		if (block)
		{
			offset += len & ~0x1f;
			misalignedbytes = len & 0x1f;

			/*** Do same shuffle as destination alignment ***/
			ARAMFetch(aramfix, dst + offset, 32);
			memcpy(aramfix, src + offset, misalignedbytes);
			DCFlushRange(aramfix, 32);
			AR_StartDMA(ARAM_WRITE, (u32) aramfix, (u32) dst + offset, 32);
			while (AR_GetDMAStatus());
		}
	}
}

/* Boot stub (Swiss' ARAMStub), copied to high memory; enter only via aram_run_stub().
 * r3 entry, r4 RAM dst, r5 ARAM src, r6 length, r7/r8 invalidate len/32 and start, r9/r10 zero len/32 and start. */
__asm__(
"	.text\n"
"	.balign 4\n"
"	.globl aram_stub_start\n"
"	.globl aram_stub_end\n"
"aram_stub_start:\n"
"	mtctr 9\n"
"1:	dcbz 0,10\n"
"	addi 10,10,32\n"
"	bdnz 1b\n"

"	mtctr 7\n"
"2:	dcbi 0,8\n"
"	addi 8,8,32\n"
"	bdnz 2b\n"

"	lis 8,0xcc00\n"
"	ori 8,8,0x3004\n"
"	lis 7,0\n"
"	stw 7,0(8)\n"

"	mfmsr 8\n"
"	rlwinm 8,8,0,17,15\n"
"	ori 8,8,8194\n"
"	mtmsr 8\n"

"	lis 7,0xcc00\n"
"	ori 7,7,0x5020\n"
"	stw 4,0(7)\n"		/*** Store Memory Address ***/
"	stw 5,4(7)\n"		/*** Store ARAM Address ***/
"	stw 6,8(7)\n"		/*** Store Length ***/

"	lis 7,0xcc00\n"
"	ori 7,7,0x500a\n"
"3:	lhz 5,0(7)\n"
"	andi. 5,5,0x200\n"
"	cmpwi 5,5,0\n"
"	bne 3b\n"			/*** Wait DMA Complete ***/

	/*** Flush it all again ***/
"	lis 7,0x30\n"
"	lis 8,0x8000\n"
"	mtctr 7\n"
"4:	dcbst 0,8\n"
"	sync\n"
"	icbi 0,8\n"
"	addi 8,8,8\n"
"	bdnz 4b\n"
"	isync\n"

"	mtlr 3\n"
"	li 0,0\n"
"	lis 1,0x8160\n"
"	li 2,0\n"
"	li 3,0\n"
"	li 4,0\n"
"	li 5,0\n"
"	li 6,0\n"
"	li 7,0\n"
"	li 8,0\n"
"	li 9,0\n"
"	li 10,0\n"
"	li 11,0\n"
"	li 12,0\n"
"	li 13,0\n"
"	li 14,0\n"
"	li 15,0\n"
"	li 16,0\n"
"	li 17,0\n"
"	li 18,0\n"
"	li 19,0\n"
"	li 20,0\n"
"	li 21,0\n"
"	li 22,0\n"
"	li 23,0\n"
"	li 24,0\n"
"	li 25,0\n"
"	li 26,0\n"
"	li 27,0\n"
"	li 28,0\n"
"	li 29,0\n"
"	li 30,0\n"
"	li 31,0\n"
"	blr\n"				/*** Boot DOL ***/
"aram_stub_end:\n"
);

extern const char aram_stub_start[], aram_stub_end[];

void __InitFPRS(void);
void __SYS_InitTime(void);

static void aram_run_stub(void)
{
	BOOTSTUB stub;
	char *p;
	u32 stublen = aram_stub_end - aram_stub_start;

	if (_len & 0x1f) _len = (_len & ~0x1f) + 0x20;

	/*** Copy the stub to 81300000 ***/
	if (_dst + _len < 0x81300000) p = (void *) 0x81300000;
	else p = (void *) (_dst + _len);
	memcpy(p, aram_stub_start, stublen);

	DCFlushRangeNoSync(p, stublen); _sync();
	ICInvalidateRange(p, stublen);

	__InitFPRS();

	stub = (BOOTSTUB) p;
	stub((u32) _entrypoint, _dst, _src, _len | 0x80000000, _len >> 5, _dst, ((u32) p - 0x80003100) >> 5, 0x80003100);
}

static void ARAMRun(u32 entrypoint, u32 dst, u32 src, u32 len)
{
	_entrypoint = entrypoint | 0x80000000;
	_dst = dst | 0x80000000;
	_src = src;
	_len = len;

	SYS_ResetSystem(SYS_SHUTDOWN, 0, FALSE);
	__SYS_InitTime();

	/*** Shutdown all threads and exit to this method ***/
	__lwp_thread_stopmultitasking(aram_run_stub);
}

/*--- DOL Decoding functions -----------------------------------------------*/

static void DOLMinMax(DOLHEADER * dol)
{
	int i;

	maxaddress = 0;
	minaddress = 0xffffffff;

	for (i = 0; i < MAXTEXTSECTION; i++)
	{
		if (dol->textOffset[i] && dol->textLength[i])
		{
			if (dol->textAddress[i] < minaddress)
				minaddress = dol->textAddress[i];
			if ((dol->textAddress[i] + dol->textLength[i]) > maxaddress)
				maxaddress = dol->textAddress[i] + dol->textLength[i];
		}
	}

	for (i = 0; i < MAXDATASECTION; i++)
	{
		if (dol->dataOffset[i] && dol->dataLength[i])
		{
			if (dol->dataAddress[i] < minaddress)
				minaddress = dol->dataAddress[i];
			if ((dol->dataAddress[i] + dol->dataLength[i]) > maxaddress)
				maxaddress = dol->dataAddress[i] + dol->dataLength[i];
		}
	}
}

/* Moves the DOL sections into ARAM at their final layout, then starts it.
 * Only returns (0) when the file is refused. */
int run_dol(unsigned char *dol, unsigned int len, const char *path)
{
	DOLHEADER hdr, *dolhdr = &hdr;
	u32 sizeinbytes;
	int i;
	int pass_argv = 0;

	if (dol_check(dol, len)) return 0;
	memcpy(&hdr, dol, sizeof(hdr));     /* a copy: no reading the file buffer through a struct pointer */

	/*** Make sure ARAM subsystem is alive! ***/
	AR_Reset();
	AR_Init(NULL, 0); /*** No ARAM stack: all of it is needed ***/
	AR_Clear(AR_ARAMINTALL);

	DOLMinMax(dolhdr);
	sizeinbytes = maxaddress - minaddress;

	if ((ARAMSTART + sizeinbytes) > AR_GetInternalSize())
		return 0;

	for (i = 0; i < MAXTEXTSECTION; i++)
	{
		if (dolhdr->textOffset[i] && dolhdr->textLength[i])
		{
			/* libogc programs mark the word after their entry point when they accept argv */
			if (dolhdr->entryPoint >= dolhdr->textAddress[i] &&
			    dolhdr->entryPoint + 8 <= dolhdr->textAddress[i] + dolhdr->textLength[i])
			{
				u32 *entry = (u32 *) (dol + (dolhdr->entryPoint - dolhdr->textAddress[i]) + dolhdr->textOffset[i]);
				if (entry[1] == ARGV_MAGIC) pass_argv = 1;
			}
			ARAMPut(dol + dolhdr->textOffset[i], (char *) ((dolhdr->textAddress[i] - minaddress) + ARAMSTART),
			        dolhdr->textLength[i]);
		}
	}

	for (i = 0; i < MAXDATASECTION; i++)
	{
		if (dolhdr->dataOffset[i] && dolhdr->dataLength[i])
		{
			ARAMPut(dol + dolhdr->dataOffset[i], (char *) ((dolhdr->dataAddress[i] - minaddress) + ARAMSTART),
			        dolhdr->dataLength[i]);
		}
	}

	/*** Pass argv[0]: the command line goes to the top of memory, which the boot stub leaves alone ***/
	if (pass_argv && path && *path)
	{
		static struct __argv argv ATTRIBUTE_ALIGN(32);
		size_t plen = strlen(path) + 1;
		char *cmd = SYS_AllocArenaMemHi(plen, 1);
		if (cmd)
		{
			memcpy(cmd, path, plen);
			DCFlushRange(cmd, plen);
			memset(&argv, 0, sizeof(argv));
			argv.argvMagic = ARGV_MAGIC;
			argv.commandLine = cmd;
			argv.length = plen;
			ARAMPut((unsigned char *) &argv, (char *) ((dolhdr->entryPoint + 8 - minaddress) + ARAMSTART), sizeof(struct __argv));
		}
	}

	ARAMRun(dolhdr->entryPoint, minaddress, ARAMSTART, sizeinbytes);

	return 1;
}
