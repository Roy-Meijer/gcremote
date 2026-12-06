/* dol_check - decide whether a file is a DOL the loader can start. */
#include <stddef.h>
#include "dolrun.h"

#define DOLHDRLENGTH 256
#define NSEC         18          /* 7 text + 11 data sections */
#define ARAMSTART    0x10000

static unsigned int be32(const unsigned char *p)
{
	return ((unsigned int)p[0] << 24) | ((unsigned int)p[1] << 16) | ((unsigned int)p[2] << 8) | p[3];
}

/* Header layout, all big-endian words: 18 file offsets, 18 load addresses,
 * 18 lengths, bss address, bss length, entry point. */
const char *dol_check(const unsigned char *dol, unsigned int len)
{
	unsigned int lo = 0xffffffff, hi = 0, entry;
	int i, sections = 0;

	if (!dol || len < DOLHDRLENGTH) return "file is smaller than a DOL header";
	if (be32(dol) != DOLHDRLENGTH && be32(dol) != 0x0620)
		return "not a DOL file";

	for (i = 0; i < NSEC; i++)
	{
		unsigned int off = be32(dol + 4 * i);
		unsigned int adr = be32(dol + 4 * (NSEC + i));
		unsigned int sz  = be32(dol + 4 * (2 * NSEC + i));
		if (!off || !sz) continue;
		sections++;
		if (off > len || sz > len - off) return "a section runs past the end of the file";
		if (adr < 0x80003100 || adr >= 0x81700000 || sz > 0x81700000 - adr)
			return "a section loads outside main memory";
		if (adr < lo) lo = adr;
		if (adr + sz > hi) hi = adr + sz;
	}
	if (!sections) return "no sections";
	entry = be32(dol + 4 * (3 * NSEC + 2));
	if (entry < lo || entry >= hi)
		return "entry point is outside the program";
	if (ARAMSTART + (hi - lo) > 0x1000000)
		return "too large for the 16 MiB auxiliary RAM";
	return NULL;
}
