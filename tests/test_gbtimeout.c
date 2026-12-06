/* the wait for the save blocks after a Game Boy write (gbpl_fresh_timeout_ms in source/gbplink.h), and which block
 * to ask the reader for (gbpl_seek_target) */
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
	check("a key step waits while the time is before its end", gbpl_before(100, 112));
	check("a key step ends on the tick", !gbpl_before(112, 112));
	check("a key step ends after the tick too", !gbpl_before(113, 112));
	/* 8 ROM blocks and 2 save blocks: the reader shows save 0, 1, then ROM 0-7 (places 0-9) */
	u8 got[10] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
	check("nothing missing: no request", gbpl_seek_target(got, 8, 2, 1, 4, 2) == -1);
	got[6] = 0;                                                     /* ROM block 6, place 8 */
	check("a block 4 places on with 2 allowed: asked for", gbpl_seek_target(got, 8, 2, 1, 4, 2) == 6);
	check("a block 2 places on: it comes anyway", gbpl_seek_target(got, 8, 2, 1, 6, 2) == -1);
	got[6] = 1; got[9] = 0;                                         /* save block 1, place 1: after the end of the ROM */
	check("a save block after the cycle wraps", gbpl_seek_target(got, 8, 2, 1, 7, 2) == 0x8001);
	got[9] = 1; got[0] = 0;
	check("ROM blocks not wanted: a missing one is no reason", gbpl_seek_target(got, 8, 2, 0, 7, 2) == -1);
	printf("gbtimeout: %d failed\n", fails);
	return fails != 0;
}
