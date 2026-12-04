/* the wait for the save blocks after a Game Boy write (gbpl_fresh_timeout_ms in source/gbplink.h) */
#include <stdio.h>
#include "gbplink.h"

static int fails;
static void check(const char *n, int ok) { if (!ok) { printf("FAIL %s\n", n); fails++; } }

int main(void)
{
	/* a 1 MB game (512 ROM blocks of 2 KB) with a 32 KB save: one cycle is about 140 s, the old 90 s fell short */
	check("1 MB game with 32 KB save waits longer than one 140 s cycle", gbpl_fresh_timeout_ms(512, 16) > 140000);
	check("a 32 KB game with a small save keeps a minute of slack", gbpl_fresh_timeout_ms(16, 1) >= 60000 + 17 * 350);
	check("capped at 20 minutes", gbpl_fresh_timeout_ms(4096, 64) == 1200000);
	check("exact value", gbpl_fresh_timeout_ms(100, 20) == 120 * 350 + 60000);
	printf("gbtimeout: %d failed\n", fails);
	return fails != 0;
}
