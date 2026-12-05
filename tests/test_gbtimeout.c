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
	gbpl_read_watch watch = {0};
	check("insertion starts a header wait", !gbpl_read_stalled(&watch, 300, 0));
	check("a short header wait is not a stall", !gbpl_read_stalled(&watch, 10299, 0));
	check("no valid data for ten seconds is a stall", gbpl_read_stalled(&watch, 10300, 0));
	check("a valid frame clears the stall", !gbpl_read_stalled(&watch, 10400, 1));
	check("even a valid frame containing a repeat counts as activity", !gbpl_read_stalled(&watch, 21000, 2));
	check("a stalled read is detected even after some frames arrived", gbpl_read_stalled(&watch, 31000, 2));
	check("give a newly switched reader time to send its first picture", !gbpl_reader_needs_restart(0, 0, 0, 4999));
	check("restart an unresponsive reader when the slot is empty", gbpl_reader_needs_restart(0, 0, 0, 5000));
	check("a stalled read re-arms only after removing the cartridge",
	      !gbpl_reader_needs_restart(1, 1, 1, 20000) && gbpl_reader_needs_restart(0, 1, 1, 20000));
	check("don't reset a confirmed, idle reader", !gbpl_reader_needs_restart(0, 0, 1, 60000));
	printf("gbtimeout: %d failed\n", fails);
	return fails != 0;
}
