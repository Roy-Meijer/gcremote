/* Host-test stand-in for the DOL loader: checks the file like the real one, then
 * "boots" by printing a line and ending the process with exit code 77. */
#include <stdio.h>
#include <stdlib.h>
#include "sidestep.h"

int run_dol(unsigned char *dol, unsigned int len, const char *path)
{
	printf("FAKE BOOT argv0 %s\n", path ? path : "(none)");
	const char *why = dol_check(dol, len);
	if (why) { printf("FAKE BOOT refused: %s\n", why); return 0; }
	printf("FAKE BOOT of %u bytes, entry %02x%02x%02x%02x\n", len, dol[0xE0], dol[0xE1], dol[0xE2], dol[0xE3]);
	fflush(stdout);
	exit(77);
}
