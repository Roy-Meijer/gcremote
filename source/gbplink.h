/* gbplink.h - the GBA inside a Game Boy Player (console: gbplink.c, Linux tests: tests/fakegba.c).
 * Results like gbalink.h: 0 done, 1 no cartridge or a different one, -1 no answer. */
#ifndef GBPLINK_H
#define GBPLINK_H
#include <gctypes.h>

extern char gbpl_note[96];                                         /* why the last try failed, or what the Player is doing */
extern int gbpl_note_level;                                        /* 0 plain, 1 warning, 2 error: the level of the log line of that note */
int gbpl_present(int *inserted);                                   /* cheap look at the Player and its cartridge switch */
void gbp_dma(int write, u32 reg, u8 *buf);                         /* one 32-byte register block */
int gbpl_find(int attached);                                       /* 0: our GBA program runs, 1: the Game Boy program, -1: neither */
int gbpl_cart_inserted(void);                                      /* switch state from the last gbpl_find */
int gbpl_gb_preparing(void);
void gbpl_gb_rearm_after_removal(int stalled);
int gbpl_info(u8 *hdr, s32 *romsize, u32 *savesize);
int gbpl_read(const u8 *hdr, u32 off, u8 *buf, u32 n);          /* a part of the ROM; -2: the checks failed, read it again */
int gbpl_save_read(const u8 *hdr, u8 *buf, u32 size);
int gbpl_save_write(const u8 *hdr, const u8 *buf, u32 size);   /* buf NULL clears the save */
int gbpl_save_size(const u8 *hdr, u32 size);                    /* an EEPROM save of unclear size is this big (0x200, 0x2000) */
int gbpl_bios(u8 *buf);
void gbpl_stop(void);                                             /* before another program starts */

/* Game Boy cartridges: what came through the picture so far */
typedef struct {
	int cart;                        /* a Game Boy cartridge is in */
	u8 hdr[0x50];                    /* its header, $0100-$014F */
	u32 romsize, savesize;           /* bytes */
	u32 have, need;                  /* blocks of 2 KB */
	int state, pass;
	u32 bad;                         /* pictures thrown away: the block's sums did not match */
	u32 frames;                      /* valid data frames, including repeated blocks */
	int wblk;                        /* the Game Boy's last write: the block (with state 8) */
} gbpl_gb_t;

/* time base ticks: now is still before until. Not diff_ticks(now, until) > 0: that takes until for the later one and
 * is never below 0, so a wait on it ended only on the exact tick (a Game Boy save write waited for ever) */
static inline int gbpl_before(u64 now, u64 until) { return (s64)(now - until) < 0; }

typedef struct { u32 frames, last_ms; int active; } gbpl_read_watch;

static inline int gbpl_read_stalled(gbpl_read_watch *watch, u32 now, u32 frames)
{
	if (!watch->active || watch->frames != frames) {
		*watch = (gbpl_read_watch){ frames, now, 1 };
	}
	return now - watch->last_ms >= 10000u;
}

static inline int gbpl_reader_needs_restart(int inserted, int stalled, int confirmed, u32 since_switch_ms)
{
	return !inserted && (stalled || (!confirmed && since_switch_ms >= 5000u));
}

int gbpl_gb_collect(u32 ms, gbpl_gb_t *st);                        /* -> new blocks */
int gbpl_gb_parts(u8 **rom, u8 **save, u8 **got);                  /* the buffers, one got flag per block (ROM, then save) */
void gbpl_gb_forget(void);
u32 gbpl_gb_save_got(u32 *of);                                    /* save blocks in so far */
int gbpl_gb_writable(const u8 *hdr);                              /* a save on this cartridge type can be written (hdr = $0100-$014F) */
int gbpl_gb_save_write(const u8 *save, u32 size);                 /* through the keys, block by block; 0 when every block was acknowledged */
/* how long to wait for all the save blocks after a write: one picture cycle (save blocks and ROM blocks, about
 * 0.35 s each) plus 60 s, at most 20 minutes; one missed save block comes again only after the whole ROM */
static inline u32 gbpl_fresh_timeout_ms(u32 nrom, u32 nsave)
{
	u64 ms = (u64)(nrom + nsave) * 350 + 60000;
	return ms > 1200000 ? 1200000 : (u32)ms;
}
int gbpl_gb_save_fresh(u8 *save, u32 size);                       /* the save as the pictures show it now (after a write) */

/* The reader shows the save blocks, then the ROM blocks, over and over; shown is the place in that cycle of the block
 * just seen. The first block still needed after it (got: ROM flags, then save flags; rom 0: ROM blocks are not
 * wanted) as the reader numbers it (a save block is $8000 + n), when it is more than ahead places on; else -1: it
 * comes soon anyway, or nothing is needed */
static inline int gbpl_seek_target(const u8 *got, u32 nrom, u32 nsave, int rom, u32 shown, u32 ahead)
{
	u32 total = nrom + nsave;
	for (u32 d = 1; d < total; d++) {
		u32 pos = (shown + d) % total;
		int save = pos < nsave;
		if ((!save && !rom) || got[save ? nrom + pos : pos - nsave]) continue;
		return d > ahead ? (int)(save ? 0x8000u | pos : pos - nsave) : -1;
	}
	return -1;
}
void gbpl_gb_seek_needed(void);                                   /* asks the reader for a block still needed when it is far on */
u32 gbpl_gb_asked(void);                                          /* requests the reader took for this cartridge */
void gbpl_gb_want_rom(int on);                                    /* collect ROM blocks (fresh) or drop them */
int gbpl_gb_rom_get(u32 off, u8 *dst, u32 len);                   /* 0 in and copied, 1 not yet, -1 none */
u32 gbpl_gb_rom_got(u32 *of);                                     /* ROM blocks of 2 KB collected so far, *of: all of them */
#endif
