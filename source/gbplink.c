/*
 * gbplink.c - the GBA inside a Game Boy Player, reached over the Player's serial port (no cable).
 * Registers as found in the Player's own disc software: 32-byte ARAM DMA at 0x01000000 + reg << 20.
 *   0x10 test     reads back inverted, once
 *   0x14 control  read: bit 0 Game Boy cartridge (only while the GBA has power), bit 1 cartridge in.
 *                 Write: 0x04 power, 0x08 run, 0x10 interrupts off, 0x80 the GBA's serial port goes
 *                 to the front link port (always so with a Game Boy cartridge)
 *   0x15 serial   byte 31: 0x80 starts a 32-bit transfer, 0x08 our data line while idle,
 *                 0x04 (read) the GBA's data line
 *   0x19 data     written to bytes 28-31, read from bytes 25/27/29/31
 *   0x1c keys     byte 31, a held key is 1
 * Powered up with START+SELECT held, the BIOS skips the cartridge and waits for a Normal-mode
 * multiboot (GBATEK); then gba/sio.c answers. Results like gbalink.c.
 * The GBA is powered only for work and switched off after IDLE_MS; the cartridge slot bits can be
 * read while it is off, and what the last look found is kept until the cartridge goes out.
 * Game Boy cartridges: with the slot empty the GBA gets gb/gbdump.asm and switches to
 * Game Boy Color mode; a Game Boy cartridge put in then shows its save and ROM block by block in the
 * picture (register 0x11, 40 pieces of 4 lines per picture), which gbdecode.c reads.
 */
#include <gccore.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <unistd.h>
#include <ogc/timesupp.h>
#include "gbplink.h"
#include "logfmt.h"
#include "gbpsio.h"
#include "gbdecode.h"
#include "gbkeys.h"
#include "../gba/watch.h"

extern const u8 gba_mb_sio_gba[];
extern const u32 gba_mb_sio_gba_size;
extern const u8 gbdump_bin[];
extern const u32 gbdump_bin_size;

#define REG_TEST     0x10
#define REG_CONTROL  0x14
#define REG_SIOCNT   0x15
#define REG_SIODATA  0x19
#define REG_KEYS     0x1c
#define CTL_GB       0x01
#define CTL_CART     0x02
#define CTL_POWER    0x04
#define CTL_RUN      0x08
#define CTL_NOIRQ    0x10
#define CTL_FRONT    0x80
#define SIO_START    0x80
#define SIO_SO       0x08
#define SIO_SI       0x04
#define KEY_SELECT   0x04
#define KEY_START    0x08
#define IDLE_MS      20000

static u8 blk[32] ATTRIBUTE_ALIGN(32);
static mutex_t lock = LWP_MUTEX_NULL;
static int ar_ready, booted, boot_failed, powered, restarted, gb_cart;
static volatile int stopping, booting;    /* gbpl_stop: nothing switches the GBA on any more */
static int handshake, lost;                /* our program runs: it holds its line low while it waits for a word */
static u64 last_use;
static struct { int known; u8 hdr[0xC0]; s32 rom; u32 save; } kept;   /* the last look at the cartridge */
static int gb_running, gb_tries, cart_inserted;
static atomic_int gb_preparing;
static int gb_frame_seen, gb_rearm;
static u64 gb_prepare_started, gb_switch_sent;
static u8 gb_held;                                                  /* the keys the Game Boy sees now */
static int gb_writing;                                              /* a save write or a request runs: the keys are its own */
static u32 gb_shown, gb_shown_n, gb_seek_looked;                    /* the cycle place of the last block seen, blocks seen, at the last look */
static int gb_shown_new, gb_seek_tries;                             /* that block was new; requests since the last new block */
static u32 gb_asked;                                                /* requests the reader took for this cartridge */
static u8 av[4096] ATTRIBUTE_ALIGN(32);
char gbpl_note[96];
int gbpl_note_level;                                               /* how bad it is: 0 plain, 1 warning, 2 error (set with the note, the log line takes it) */
#define NOTE(level, ...) do { snprintf(gbpl_note, sizeof(gbpl_note), __VA_ARGS__); gbpl_note_level = (level); } while (0)

static u32 ms_since(u64 t0) { return (u32)ticks_to_millisecs(diff_ticks(t0, gettime())); }

/* one ARAM DMA; the caller holds the lock with interrupts off. As the Player's own software does:
 * wait for the ARAM interrupt flag (DSP control bit 0x20), then acknowledge it; the DMA busy bit
 * clears too early here. */
static void ar_dma(int write, u32 ar, u8 *buf, u32 len)
{
	vu16 *const csr = (vu16 *)0xCC00500A;
	/* not AR_Init: its expansion-ARAM probe writes into the Player's registers. The Player's own
	 * software sets the ARAM controller to 16 MB inside and a 16 MB expansion window (0x5B). */
	if (!ar_ready) { *(vu16 *)0xCC005012 = 0x5B; ar_ready = 1; }
	if (write) DCFlushRange(buf, len);
	else DCInvalidateRange(buf, len);
	AR_StartDMA(write ? AR_MRAMTOARAM : AR_ARAMTOMRAM, (u32)buf, ar, len);
	u64 t0 = gettime();
	while (!(*csr & 0x20) && ticks_to_microsecs(diff_ticks(t0, gettime())) < 10000);
	*csr = *csr & ~0x88;                     /* writing the 0x20 back clears it; 0x80/0x08 are other flags */
	if (!write) DCInvalidateRange(buf, len);
}

void gbp_dma(int write, u32 reg, u8 *buf)
{
	if (lock == LWP_MUTEX_NULL) LWP_MutexInit(&lock, false);
	LWP_MutexLock(lock);
	u32 level = IRQ_Disable();
	ar_dma(write, reg << 20, buf, 32);
	IRQ_Restore(level);
	LWP_MutexUnlock(lock);
}

static u8 reg_get(u32 reg) { gbp_dma(0, reg, blk); return blk[31]; }
static void reg_set(u32 reg, u8 v) { memset(blk, 0, 32); blk[31] = v; gbp_dma(1, reg, blk); }

/* one 32-bit exchange: the GBA's word comes back */
static u32 xchg(u32 out)
{
	if (stopping) { lost = 1; return 0; }
	u64 t0 = last_use = gettime();
	if (handshake) while (reg_get(REG_SIOCNT) & SIO_SI) if (ms_since(t0) > 50) { lost = 1; return 0; }
	memset(blk, 0, 32);
	blk[28] = out >> 24; blk[29] = out >> 16; blk[30] = out >> 8; blk[31] = out;
	gbp_dma(1, REG_SIODATA, blk);
	reg_set(REG_SIOCNT, SIO_START | SIO_SO);
	t0 = gettime();
	while ((reg_get(REG_SIOCNT) & SIO_START) && ms_since(t0) < 5);
	gbp_dma(0, REG_SIODATA, blk);
	u32 in = (u32)blk[25] << 24 | blk[27] << 16 | blk[29] << 8 | blk[31];
	if (!handshake) for (t0 = gettime(); ticks_to_microsecs(diff_ticks(t0, gettime())) < 100; );   /* the BIOS needs a pause between words */
	return in;
}

/* the test register echoes a write inverted; a single check now and then fails, so it is retried */
static int present(void)
{
	static u8 back[32] ATTRIBUTE_ALIGN(32);
	for (int tries = 0; tries < 3; tries++) {
		memset(blk, 0x5A, 32);
		gbp_dma(1, REG_TEST, blk);
		gbp_dma(0, REG_TEST, back);
		int ok = 1;
		for (int i = 1; i < 32; i++) if (back[i] != 0xA5) ok = 0;
		if (ok) return 1;
	}
	return 0;
}
int gbpl_present(int *inserted)
{
	if (stopping || !present()) return 0;
	*inserted = !!(reg_get(REG_CONTROL) & CTL_CART);
	return 1;
}

/* waits until the GBA offers SIO_READY */
static int gba_sync(u32 ms)
{
	u64 t0 = gettime();
	do {
		if (xchg(0) == SIO_READY) { lost = 0; return 0; }
		usleep(1000);
	} while (ms_since(t0) < ms);
	return -1;
}

static u32 crc_round(u32 c, u32 d, u32 x)
{
	c ^= d;
	for (int i = 0; i < 32; i++) c = (c & 1) ? (c >> 1) ^ x : c >> 1;
	return c;
}

static const u8 logo[156] = {
	0x24,0xFF,0xAE,0x51,0x69,0x9A,0xA2,0x21,0x3D,0x84,0x82,0x0A,0x84,0xE4,0x09,0xAD,0x11,0x24,0x8B,0x98,0xC0,0x81,0x7F,0x21,0xA3,0x52,
	0xBE,0x19,0x93,0x09,0xCE,0x20,0x10,0x46,0x4A,0x4A,0xF8,0x27,0x31,0xEC,0x58,0xC7,0xE8,0x33,0x82,0xE3,0xCE,0xBF,0x85,0xF4,0xDF,0x94,
	0xCE,0x4B,0x09,0xC1,0x94,0x56,0x8A,0xC0,0x13,0x72,0xA7,0xFC,0x9F,0x84,0x4D,0x73,0xA3,0xCA,0x9A,0x61,0x58,0x97,0xA3,0x27,0xFC,0x03,
	0x98,0x76,0x23,0x1D,0xC7,0x61,0x03,0x04,0xAE,0x56,0xBF,0x38,0x84,0x00,0x40,0xA7,0x0E,0xFD,0xFF,0x52,0xFE,0x03,0x6F,0x95,0x30,0xF1,
	0x97,0xFB,0xC0,0x85,0x60,0xD6,0x80,0x25,0xA9,0x63,0xBE,0x03,0x01,0x4E,0x38,0xE2,0xF9,0xA2,0x34,0xFF,0xBB,0x3E,0x03,0x44,0x78,0x00,
	0x90,0xCB,0x88,0x11,0x3A,0x94,0x65,0xC0,0x7C,0x63,0x87,0xF0,0x3C,0xAF,0xD6,0x25,0xE4,0x8B,0x38,0x0A,0xAC,0x72,0x21,0xD4,0xF8,0x07 };

/* the program with the header fields the BIOS checks filled in */
static u8 byte_at(u32 i)
{
	if (i >= 4 && i < 0xA0) return logo[i - 4];
	if (i == 0xB2) return 0x96;
	if (i == 0xBD) {
		u8 sum = 0;
		for (u32 k = 0xA0; k < 0xBD; k++) sum += byte_at(k);
		return -(sum + 0x19);
	}
	return i < gba_mb_sio_gba_size ? gba_mb_sio_gba[i] : 0;
}

/* GBATEK "Multiboot Transfer Protocol", Normal mode: the slave's 16 bits come back in the top half */
static int multiboot(void)
{
	u32 size = (gba_mb_sio_gba_size + 15) & ~15, r = 0, i;
	if (size < 0x1C0) size = 0x1C0;
	handshake = 0;
	u64 t0 = gettime();
	for (int ok = 0; ok < 15; ) {                                   /* the BIOS needs some tries, with pauses, to change mode */
		r = xchg(0x6202);
		if ((r >> 16) == 0x7202) { ok++; continue; }
		ok = 0;
		if (stopping) return -1;
		if (ms_since(t0) > 8000) { char hx[12]; NOTE(2, "no multiboot answer (last %s)", fmt_hex(hx, (unsigned)r, 8)); return -1; }
		usleep(20000);
	}
	if ((xchg(0x6102) >> 16) != 0x7202) { NOTE(2, "no recognition"); return -1; }
	for (i = 0; i < 0xC0; i += 2) xchg(byte_at(i) | byte_at(i + 1) << 8);
	xchg(0x6200);
	xchg(0x6202);
	const u32 pp = 0xD1;                                            /* palette: fixed colour */
	t0 = gettime();
	do r = xchg(0x6300 | pp); while ((r >> 24) != 0x73 && ms_since(t0) < 1000);
	if ((r >> 24) != 0x73) { char hx[12]; NOTE(2, "no client data (%s)", fmt_hex(hx, (unsigned)r, 8)); return -1; }
	u32 cc = (r >> 16) & 0xFF, hh = (0x11 + cc + 0xFF + 0xFF) & 0xFF;
	xchg(0x6400 | hh);
	usleep(62500);
	r = xchg((size - 0xC0) / 4 - 0x34);
	u32 rr = (r >> 16) & 0xFF;
	u32 c = 0xC387, m = pp | cc << 8 | 0xFF << 16 | 0xFFu << 24, f = hh | rr << 8 | 0xFF << 16 | 0xFFu << 24;
	for (i = 0xC0; i < size; i += 4) {
		u32 d = byte_at(i) | byte_at(i + 1) << 8 | byte_at(i + 2) << 16 | (u32)byte_at(i + 3) << 24;
		c = crc_round(c, d, 0xC37B);
		m = 0x6F646573 * m + 1;
		xchg(d ^ (0xFE000000 - i) ^ m ^ 0x43202F2F);
	}
	t0 = gettime();
	do r = xchg(0x0065); while ((r >> 16) != 0x0075 && ms_since(t0) < 1000);
	xchg(0x0066);
	c = crc_round(c, f, 0xC37B);
	r = xchg(c & 0xFFFF);
	handshake = 1;
	if (gba_sync(8000))                                             /* the BIOS finishes its logo first */ { char h1[12], h2[12]; NOTE(2, "program did not start (crc %s, got %s)", fmt_hex(h1, (unsigned)(c & 0xFFFF), 4), fmt_hex(h2, (unsigned)r, 8)); return -1; }
	return 0;
}

static void keys(u8 held) { memset(blk, 0, 32); blk[31] = held; gbp_dma(1, REG_KEYS, blk); }

static void zone_off(void)
{
	reg_set(REG_CONTROL, (reg_get(REG_CONTROL) & ~(CTL_POWER | CTL_RUN)) | CTL_NOIRQ);
	powered = booted = gb_running = 0;
	gb_frame_seen = gb_rearm = 0;
	atomic_store(&gb_preparing, 0);
}

/* powers the GBA up with START+SELECT held (the two steps as in the Player's own software) and
 * sends our program; the Player's interrupts stay off, its picture and sound are not fetched.
 * Whether a Game Boy cartridge is in only shows in the control register while the GBA has power:
 * then it starts that game by itself and never answers. */
static int boot(void)
{
	int r = -1;
	booting = 1;
	u8 c = (reg_get(REG_CONTROL) & ~(CTL_POWER | CTL_RUN)) | CTL_NOIRQ;
	if (!stopping) {
		powered = 1;
		reg_set(REG_CONTROL, c);
		usleep(300000);
		keys(KEY_START | KEY_SELECT);
		reg_set(REG_CONTROL, c | CTL_POWER);
		usleep(100000);
		reg_set(REG_CONTROL, c | CTL_POWER | CTL_RUN);
		usleep(500000);
		u8 now = reg_get(REG_CONTROL);
		if (now & CTL_GB) gb_cart = 1;
		else {
			reg_set(REG_CONTROL, now & ~CTL_FRONT);                 /* the Player turns it on again at power-on */
			r = multiboot();
			if (r && (reg_get(REG_CONTROL) & CTL_GB)) gb_cart = 1;
		}
		keys(0);
	}
	booting = 0;
	return r;
}

/* before another program starts: the Player's GBA off, and nothing here switches it on again */
void gbpl_stop(void)
{
	if (!ar_ready) return;
	stopping = 1;
	for (int i = 0; booting && i < 150; i++) usleep(20000);
	zone_off();
}

/* the GBA on, our program answering */
static int wake(void)
{
	if (stopping || gb_cart) return -1;
	if (booted && !gba_sync(200)) return 0;
	if (boot_failed) return -1;                                     /* tried for this cartridge */
	if (booted) restarted = 1;
	booted = 0;
	for (int i = 0; i < 3 && !booted && !gb_cart && !stopping; i++) if (!boot()) booted = 1;
	if (!booted) { boot_failed = 1; zone_off(); return -1; }
	NOTE(restarted ? 1 : 0, restarted ? "program stopped answering, started again" : "program running");
	restarted = 0;
	return 0;
}

static int gb_begin(void);

/* 0: our GBA program runs, 1: the Game Boy program runs, -1: neither */
int gbpl_find(int attached)
{
	cart_inserted = 0;
	if (stopping) return -1;
	if (!attached) {
		booted = boot_failed = gb_cart = gb_running = gb_frame_seen = gb_rearm = gb_tries = 0;
		atomic_store(&gb_preparing, 0);
		kept.known = 0;
		return -1;
	}
	u8 ctl = reg_get(REG_CONTROL);
	cart_inserted = !!(ctl & CTL_CART);
	if (!powered && (ctl & (CTL_POWER | CTL_RUN))) zone_off();      /* left on by the program before us */
	if (gb_running) {
		if ((ctl & (CTL_CART | CTL_GB)) == CTL_CART) {             /* a GBA cartridge: back to GBA mode */
			zone_off();
			kept.known = 0;
		} else if (gbpl_reader_needs_restart(cart_inserted, gb_rearm, gb_frame_seen, ms_since(gb_switch_sent))) {
			int timed_out = !gb_frame_seen;
			zone_off();
			if (timed_out) {
				NOTE(1, "the Game Boy reader did not answer");
				return -1;
			}
		} else {
			if (gb_frame_seen) NOTE(0, cart_inserted ? "reading the " LW_GB_CART : "waiting for a " LW_GB_CART);
			return 1;
		}
	}
	if (!(ctl & CTL_CART)) {
		boot_failed = gb_cart = 0;
		kept.known = 0;
		if (gb_tries < 3) {
			gb_tries++;
			/* If the GBA helper is still running, gb_begin can use it without another power cycle. */
			atomic_store(&gb_preparing, 1);
			gb_prepare_started = gettime();
			if (!gb_begin()) return 1;
			atomic_store(&gb_preparing, 0);
			if (powered) zone_off();
			if (gbpl_note_level > 1) gbpl_note_level = 1;
			return -1;
		}
		if (powered) zone_off();
		NOTE(1, "the Game Boy reader did not answer");
		return -1;
	}
	gb_tries = 0;
	if (powered && ms_since(last_use) > IDLE_MS) zone_off();
	int r = gb_cart ? -1 : kept.known ? 0 : wake();
	if (gb_cart) NOTE(0, "a " LW_GB_CART ": take it out and put it in again, then it is read");
	return r;
}

int gbpl_cart_inserted(void) { return cart_inserted; }
int gbpl_gb_preparing(void) { return atomic_load(&gb_preparing); }
void gbpl_gb_rearm_after_removal(int stalled) { gb_rearm = stalled; }

static int command(int cmd, u32 ms)
{
	if (gba_sync(1000)) return -1;
	xchg(SIO_CMD | cmd);
	return gba_sync(ms);
}

/* asks the cartridge itself (the GBA is switched on for it) and keeps the answer */
static int live_info(u8 *hdr, s32 *romsize, u32 *savesize)
{
	if (wake() || command(SIO_INFO, 20000)) return -1;
	*romsize = xchg(0);
	*savesize = xchg(0);
	for (int i = 0; i < 0xC0; i += 4) {
		u32 w = xchg(0);
		hdr[i] = w; hdr[i + 1] = w >> 8; hdr[i + 2] = w >> 16; hdr[i + 3] = w >> 24;
	}
	if (lost) return -1;
	/* Do not cache a partial identity or offer writes to a cartridge that did not read cleanly. */
	u32 rom = *romsize;
	u32 save = *savesize & ~SAVE_SIZE_UNCLEAR;
	kept.known = rom >= (1u << 20) && rom <= (32u << 20) && !(rom & (rom - 1)) &&
	             (save == 0 || save == 0x200 || save == 0x2000 || save == 0x8000 || save == 0x10000 || save == 0x20000) &&
	             watch_header_ok(hdr);
	if (!kept.known) return 1;
	memcpy(kept.hdr, hdr, 0xC0);
	kept.rom = *romsize;
	kept.save = *savesize;
	return 0;
}

/* what the last look found, while the cartridge stayed in */
int gbpl_info(u8 *hdr, s32 *romsize, u32 *savesize)
{
	if (!kept.known) return live_info(hdr, romsize, savesize);
	memcpy(hdr, kept.hdr, 0xC0);
	*romsize = kept.rom;
	*savesize = kept.save;
	return *romsize < 0 ? 1 : 0;
}

static int same_cart(const u8 *hdr)
{
	u8 now[0xC0];
	s32 rom;
	u32 save;
	int r = live_info(now, &rom, &save);
	return r ? r : memcmp(now, hdr, 0xC0) ? 1 : 0;
}

/* n bytes of the ROM at off (both multiples of 4): 0, 1 another or no cartridge, -1 no answer, -2 the checks did not
 * match (a word lost or doubled on the way: read it again) */
int gbpl_read(const u8 *hdr, u32 off, u8 *buf, u32 n)
{
	int r = same_cart(hdr);
	if (r) return r;
	if (command(SIO_READ, 2000)) return -1;
	xchg(off);
	xchg(n);
	if (xchg(0) != n) return lost ? -1 : 1;
	u32 a = 0, b = 0;
	for (u32 i = 0; i < n; i += 4) {
		u32 w = xchg(0);
		a += w; b += a;
		buf[i] = w; buf[i + 1] = w >> 8; buf[i + 2] = w >> 16; buf[i + 3] = w >> 24;
	}
	u32 ga = xchg(0), gb2 = xchg(0);
	if (lost) return -1;
	return ga == a && gb2 == b ? 0 : -2;
}

int gbpl_save_read(const u8 *hdr, u8 *buf, u32 size)
{
	int r = same_cart(hdr);
	if (r) return r;
	if (command(SIO_SAVE_READ, 20000)) return -1;
	if (xchg(0) != size) return 1;
	u32 sum = 0;
	for (u32 i = 0; i < size; i += 4) {
		u32 w = xchg(0);
		sum += w;
		buf[i] = w; buf[i + 1] = w >> 8; buf[i + 2] = w >> 16; buf[i + 3] = w >> 24;
	}
	return xchg(0) == sum && !lost ? 0 : -1;
}

int gbpl_save_write(const u8 *hdr, const u8 *buf, u32 size)
{
	u8 now[0xC0];
	s32 rom;
	u32 save;
	int r = live_info(now, &rom, &save);
	if (r) return r;
	if (memcmp(now, hdr, 0xC0) || (save & ~SAVE_SIZE_UNCLEAR) != size) return 1;
	if (gba_sync(1000)) return -1;
	xchg(SIO_CMD | (buf ? SIO_SAVE_WRITE : SIO_SAVE_CLEAR));
	if (buf) for (u32 i = 0; i < size; i += 4) xchg(buf[i] | buf[i + 1] << 8 | buf[i + 2] << 16 | (u32)buf[i + 3] << 24);
	if (lost || gba_sync(30000)) return -1;
	return xchg(0) == 0 ? 0 : -1;
}

/* names the size of an EEPROM save whose data does not show it (SAVE_SIZE_UNCLEAR): 0 when the GBA now has it */
int gbpl_save_size(const u8 *hdr, u32 size)
{
	int r = same_cart(hdr);
	if (r) return r;
	if (command(SIO_SAVE_SIZE, 2000)) return -1;
	xchg(size);
	u32 now = xchg(0);
	if (lost) return -1;
	kept.save = now | (kept.save & SAVE_SIZE_UNCLEAR);
	return now == size ? 0 : 1;
}

int gbpl_bios(u8 *buf)
{
	if (wake() || command(SIO_BIOS, 5000)) return -1;
	u32 sum = 0;
	for (int i = 0; i < 0x4000; i += 4) {
		u32 w = xchg(0);
		sum += w;
		buf[i] = w; buf[i + 1] = w >> 8; buf[i + 2] = w >> 16; buf[i + 3] = w >> 24;
	}
	return xchg(0) == sum && !lost ? 0 : -1;
}

/* ---------- Game Boy cartridges ---------- */

static struct {
	gbd_t dec;
	gbpl_gb_t st;
	u8 *rom, *save, *got;           /* got: one flag per ROM block, then per save block */
	u32 nrom, nsave;
	int want_rom;                   /* ROM blocks are kept only while wanted (rom is NULL otherwise) */
} gb;
static volatile u32 gb_rom_got_n, gb_rom_of;   /* ROM blocks in, of all: for the status page, read without the lock */

/* drops the ROM blocks collected so far; with want, a fresh set is collected from now on */
static void gb_rom_reset(int want)
{
	for (u32 i = 0; gb.got && i < gb.nrom; i++) if (gb.got[i]) { gb.got[i] = 0; gb.st.have--; }
	gb_rom_got_n = 0;
	free(gb.rom);
	gb.rom = want && gb.got ? malloc(gb.nrom * 2048) : NULL;
}

void gbpl_gb_want_rom(int on)
{
	if (lock == LWP_MUTEX_NULL) LWP_MutexInit(&lock, false);
	LWP_MutexLock(lock);
	if (on != gb.want_rom) { gb.want_rom = on; gb_rom_reset(on); }
	LWP_MutexUnlock(lock);
}

/* 0: [off, off+len) of the ROM is in, copied to dst; 1: not yet; -1: no cartridge or no ROM being collected */
int gbpl_gb_rom_get(u32 off, u8 *dst, u32 len)
{
	int r = -1;
	if (lock == LWP_MUTEX_NULL) LWP_MutexInit(&lock, false);
	LWP_MutexLock(lock);
	if (gb.got && gb.rom && (u64)off + len <= (u64)gb.nrom * 2048) {
		r = 0;
		for (u32 b = off / 2048; len && b <= (off + len - 1) / 2048; b++) if (!gb.got[b]) { r = 1; break; }
		if (!r) memcpy(dst, gb.rom + off, len);
	}
	LWP_MutexUnlock(lock);
	return r;
}

static u8 gb_byte(u32 i) { return i < gbdump_bin_size ? gbdump_bin[i] : 0; }

/* our GBA program (slot empty) takes the Game Boy program and switches to Game Boy Color mode */
static int gb_begin(void)
{
	if (wake()) {
		if (!gbpl_note[0]) NOTE(2, "could not start the reader");
		return -1;
	}
	if (command(SIO_GBC, 2000)) { NOTE(2, "the reader did not accept the program"); return -1; }
	u32 n = (gbdump_bin_size + 3) & ~3, sum = 0;
	xchg(n);
	for (u32 i = 0; i < n; i += 4) {
		u32 w = gb_byte(i) | gb_byte(i + 1) << 8 | gb_byte(i + 2) << 16 | (u32)gb_byte(i + 3) << 24;
		sum += w;
		xchg(w);
	}
	u32 received_sum = xchg(0);
	cart_inserted = !!(reg_get(REG_CONTROL) & CTL_CART);
	if (cart_inserted) {
		xchg(0);
		NOTE(0, "cartridge put in while the Game Boy reader was loading (a Game Boy cartridge must go in again)");
		return -1;
	}
	if (received_sum != sum || lost) { NOTE(2, "could not load the reader"); return -1; }
	xchg(SIO_CMD | SIO_GBC);
	if (lost) { NOTE(2, "could not switch the reader to " LW_GB_FULL " mode"); return -1; }
	booted = handshake = 0;
	kept.known = 0;
	gb_running = 1;
	gb_held = 0xFF;                                                  /* not known: the next button is written */
	gb_frame_seen = gb_rearm = 0;
	gb_switch_sent = gettime();
	gbpl_gb_forget();
	gbd_reset(&gb.dec);
	NOTE(0, "preparing the Game Boy reader");
	return 0;
}

void gbpl_gb_forget(void)
{
	free(gb.rom); free(gb.save); free(gb.got);
	gb.rom = gb.save = gb.got = NULL;
	memset(&gb.st, 0, sizeof(gb.st));
	gb.nrom = gb.nsave = 0;
	gb_shown_new = gb_seek_tries = 0;
	gb_asked = 0;
	gb_rom_got_n = gb_rom_of = 0;
}

u32 gbpl_gb_rom_got(u32 *of) { *of = gb_rom_of; return gb_rom_got_n; }

/* how many of the save blocks came in since this cartridge went in (*of: all of them) */
u32 gbpl_gb_save_got(u32 *of)
{
	u32 n = 0;
	for (u32 i = 0; gb.got && i < gb.nsave; i++) n += gb.got[gb.nrom + i];
	*of = gb.got ? gb.nsave : 0;
	return n;
}

/* ---- writing a save through the keys (gb/gbdump.asm write_mode; the key stream is in gbkeys.h) ----
 * The Game Boy looks for GB_KEYS_WRITE between two pictures and answers with a picture in state 7. State 8 (with
 * the block) says the block is written, 9 that it gave up. */
#define GB_STEP_US    300                                           /* one key step; the Game Boy needs well under 100 us */

static u8 gb_keyblk[32] ATTRIBUTE_ALIGN(32), gb_ackblk[32] ATTRIBUTE_ALIGN(32);

static void gb_key(u8 k)
{
	memset(gb_keyblk, 0, 32);
	gb_keyblk[31] = k;
	gbp_dma(1, REG_KEYS, gb_keyblk);
	gb_held = k;
}

/* With the lock held: the buttons that say the GameCube has the block shown (GB_KEY_HAVE), so the reader shows the
 * next one at once; 0 lets go */
static void gb_have(u8 k)
{
	if (gb_writing || k == gb_held) return;
	memset(gb_ackblk, 0, 32);
	gb_ackblk[31] = k;
	ar_dma(1, REG_KEYS << 20, gb_ackblk, 32);
	gb_held = k;
}

/* one key step: the value stays for at least GB_STEP_US after it was written, however long other threads took in
 * between; the wait yields, so the network and the screen keep running */
static void gb_step(u8 k)
{
	gb_key(k);
	u64 until = gettime() + microsecs_to_ticks(GB_STEP_US);
	while (gbpl_before(gettime(), until)) LWP_YieldThread();
}

/* sends steps [from, to) of the block */
static void gb_stream(u32 blk, u32 len, const u8 *data, u32 from, u32 to)
{
	for (u32 i = from; i < to && !stopping; i++) gb_step(gb_step_key(i, blk, len, data));
	gb_key(0);
}

/* waits for a picture of the Game Boy in state want (8: for block blk too); 8 and 9 both end a write,
 * so 9 is reported as -1 straight away */
static int gb_wait_state(int want, u32 blk, u32 ms)
{
	gbpl_gb_t st;
	u64 t0 = gettime();
	while (ms_since(t0) < ms && !stopping) {
		gbpl_gb_collect(150, &st);
		if (st.state == want && (want != 8 || (u32)st.wblk == blk)) return 0;
		if (want == 8 && st.state == 9) return -1;
	}
	return -1;
}

/* 0 written, else why not (gb_write_why) */
static int gb_write_block(u32 blk, const u8 *data, u32 len)
{
	gb_key(GB_KEYS_WRITE);
	if (gb_wait_state(7, 0, 20000)) { gb_key(0); return 1; }       /* keys did not reach the Game Boy for ~80 s after a cartridge went in (hardware test 3 Dec) */
	gb_stream(blk, len, data, 0, gb_steps(len));
	if (!gb_wait_state(8, blk, 3500)) return 0;
	if (gb.st.state == 9) return 2;                                  /* it gave up: ask again */
	/* nothing came back: it may still wait for nibbles it missed; fill the block up with zeros and look again
	 * (the block is read back and compared anyway) */
	gb_stream(blk, len, data, gb_steps(len), gb_steps(len) + 600);
	if (!gb_wait_state(8, blk, 3500)) return 0;
	return gb.st.state == 9 ? 2 : 3;
}

static const char *const gb_write_why[] = { "", "the reader did not answer the write keys", "the reader gave up on it",
                                            "the reader did not say it was written" };

/* ---- asking for a block (gb/gbdump.asm seek): a missed block came back only after the whole cartridge ---- */
#define GB_SEEK_AHEAD 16                                            /* places: a request costs about as long as this many pictures */

/* the reader goes on from block seq; 0 when it took the request (it shows that block next) */
static int gb_seek(u32 seq)
{
	gb_writing = 1;
	gb_key(GB_KEYS_WRITE);
	int r = gb_wait_state(7, 0, 3000);
	if (!r) for (u32 i = 0; i < gb_seek_steps() && !stopping; i++) gb_step(gb_seek_key(i, seq));
	gb_key(0);
	gb_writing = 0;
	return r;
}

void gbpl_gb_seek_needed(void)
{
	if (!gb_running || !gb.got || stopping || gb_shown_n == gb_seek_looked || gb_shown_new || gb_seek_tries >= 3) return;
	gb_seek_looked = gb_shown_n;
	int seq = gbpl_seek_target(gb.got, gb.nrom, gb.nsave, gb.rom != NULL, gb_shown, GB_SEEK_AHEAD);
	if (seq < 0) return;
	gb_seek_tries++;                                                /* three requests without a new block: wait for the cycle */
	if (!gb_seek((u32)seq)) gb_asked++;
}

u32 gbpl_gb_asked(void) { return gb_asked; }

/* mappers whose RAM is plain battery RAM at $A000: MBC1, MBC2, MBC3, MBC5 and ROM+RAM. Others (MBC7, HuC1, TAMA5,
 * the camera...) keep their save behind registers and are never written */
static int gb_type_ok(u8 t)
{
	return (t >= 0x01 && t <= 0x03) || t == 0x05 || t == 0x06 || t == 0x08 || t == 0x09 || (t >= 0x0F && t <= 0x13) || (t >= 0x19 && t <= 0x1E);
}

int gbpl_gb_writable(const u8 *hdr) { return gb_type_ok(hdr[0x47]); }

int gbpl_gb_save_write(const u8 *save, u32 size)
{
	if (!gb_running || stopping || !gb.got || !size || size != gb.st.savesize || size % 16) return -1;
	if (!gb_type_ok(gb.st.hdr[0x47])) {
		char hx[12]; NOTE(0, "this cartridge type (%s) cannot be written, only read", fmt_hex(hx, gb.st.hdr[0x47], 2));
		return 2;
	}
	u32 nblocks = (size + 2047) / 2048;
	u64 t0 = gettime();
	gb_writing = 1;
	for (u32 b = 0; b < nblocks; b++) {
		u32 len = size - b * 2048 > 2048 ? 2048 : size - b * 2048;
		int r = 1;
		for (int t = 0; t < 4 && r && !stopping; t++) {
			r = gb_write_block(b, save + b * 2048, len);
			if (r && !stopping) log_info(DEVN_GBPLAYER, "save block %u of %u: %s%s", (unsigned)b + 1, (unsigned)nblocks, gb_write_why[r], t < 3 ? ", trying again" : "");
		}
		if (r) { gb_writing = 0; NOTE(2, "the " LW_GB_FULL " did not take save block %u of %u", (unsigned)b + 1, (unsigned)nblocks); return -1; }
		u32 pct = (b + 1) * 100 / nblocks;
		if (b + 1 < nblocks && pct / 25 != b * 100 / nblocks / 25) log_info(DEVN_GBPLAYER, "writing the save, %u%%", (unsigned)pct);
	}
	gb_writing = 0;
	char took[24];
	log_info(DEVN_GBPLAYER, "save sent to the cartridge in %s, reading it back", fmt_time(took, ms_since(t0)));
	return 0;
}

/* the save blocks again, from the pictures that come after the last write; 0 when all are in */
int gbpl_gb_save_fresh(u8 *save, u32 size)
{
	if (!gb_running || !gb.got || size != gb.st.savesize) return -1;
	LWP_MutexLock(lock);
	for (u32 i = 0; i < gb.nsave; i++) if (gb.got[gb.nrom + i]) { gb.got[gb.nrom + i] = 0; gb.st.have--; }
	gbd_reset(&gb.dec);
	LWP_MutexUnlock(lock);
	gbpl_gb_t st;
	u64 t0 = gettime();
	u32 limit = gbpl_fresh_timeout_ms(gb.nrom, gb.nsave);
	for (;;) {
		gbpl_gb_collect(200, &st);
		u32 of, n = gbpl_gb_save_got(&of);
		if (of && n == of) break;
		gbpl_gb_seek_needed();
		if (stopping) return -1;
		if (ms_since(t0) > limit) {
			char took[24];
			log_info(DEVN_GBPLAYER, "reading the save back: %u of %u block%s came in within %s", (unsigned)n, (unsigned)of, of == 1 ? "" : "s", fmt_time(took, limit));
			return -1;
		}
	}
	LWP_MutexLock(lock);
	memcpy(save, gb.save, size);
	LWP_MutexUnlock(lock);
	return 0;
}

int gbpl_gb_parts(u8 **rom, u8 **save, u8 **got)
{
	*rom = gb.rom; *save = gb.save; *got = gb.got;
	return gb.got ? 0 : -1;
}

/* the reader's check of a block, which it works out from a read of its own: s1 += byte, s2 += s1, 16 bits each */
static u32 block_sums(const u8 *p, u32 n)
{
	u16 a = 0, b = 0;
	while (n--) { a += *p++; b += a; }
	return a | (u32)b << 16;
}

/* a whole picture came in; a block counts only when its sums match */
static int gb_picture(void)
{
	static const u8 save_blocks[6] = {0, 1, 4, 16, 64, 32};
	static const u32 save_bytes[6] = {0, 0x800, 0x2000, 0x8000, 0x20000, 0x10000};
	const u8 *info = gb.dec.info;
	gbpl_gb_t *st = &gb.st;
	st->state = info[2];
	st->pass = info[3];
	st->wblk = info[15];
	if (gb.dec.seq == 0xFFFF) {
		gb_frame_seen = 1;
		if (!info[14] && gb.got) gbpl_gb_forget();                   /* taken out: in again means read again */
		st->cart = info[14];
		gb_have(0);                                                  /* no block shown */
		return 0;
	}
	if (block_sums(gb.dec.block, 2048) != (info[8] | info[9] << 8 | info[10] << 16 | (u32)info[11] << 24)) { st->bad++; return 0; }
	gb_frame_seen = 1;
	if (gb.got && memcmp(st->hdr, info + 16, 0x50)) gbpl_gb_forget();   /* another cartridge */
	if (!gb.got) {
		u8 romc = info[12] > 8 ? 8 : info[12], ramc = info[13] > 5 ? 0 : info[13], type = info[16 + 0x47];
		int mbc2 = type == 5 || type == 6;
		gb.nrom = 16u << romc;
		gb.nsave = mbc2 ? 1 : save_blocks[ramc];
		gb.rom = gb.want_rom ? malloc(gb.nrom * 2048) : NULL;
		gb.save = malloc(gb.nsave * 2048 + 1);
		gb.got = calloc(gb.nrom + gb.nsave, 1);
		if ((gb.want_rom && !gb.rom) || !gb.save || !gb.got) { gbpl_gb_forget(); return 0; }
		memcpy(st->hdr, info + 16, 0x50);
		st->romsize = gb.nrom * 2048;
		st->savesize = mbc2 ? 512 : save_bytes[ramc];
		st->need = gb.nrom + gb.nsave;
		st->have = 0;
		gb_rom_got_n = 0;
		gb_rom_of = gb.nrom;
	}
	st->cart = 1;
	u32 i = gb.dec.seq & 0x7FFF;
	int save = gb.dec.seq & 0x8000;
	if (save ? i >= gb.nsave : i >= gb.nrom) return 0;
	gb_have(GB_KEY_HAVE(gb.dec.seq));
	gb_shown = save ? i : gb.nsave + i;
	gb_shown_n++;
	gb_shown_new = 0;
	st->frames++;
	if (!save && !gb.rom) return 0;
	u8 *flag = gb.got + (save ? gb.nrom + i : i);
	if (*flag) return 0;
	memcpy((save ? gb.save : gb.rom) + i * 2048, gb.dec.block, 2048);
	*flag = 1;
	gb_shown_new = 1;
	gb_seek_tries = 0;
	st->have++;
	if (!save) gb_rom_got_n++;
	return 1;
}

/* Watches the picture for about ms. Each picture is read with everything else paused (the lock
 * held, interrupts off: other threads would cost whole pieces), from its top piece until 40
 * pieces are in or 25 ms passed; the rest runs in between. Returns how many new blocks came in. */
int gbpl_gb_collect(u32 ms, gbpl_gb_t *st)
{
	static u8 piece[3840] ATTRIBUTE_ALIGN(32), rb[32] ATTRIBUTE_ALIGN(32);
	static u16 px[960];
	int added = 0;
	if (!gb_running) { *st = gb.st; return 0; }
	if (lock == LWP_MUTEX_NULL) LWP_MutexInit(&lock, false);
	/* Pictures are taken with interrupts off, which starves the SD cards and the network (SD writes failed and
	 * slowed to 200 KB/s while the reader waited, hardware test 5 Dec). With the reader up and the slot empty
	 * there is nothing to read: only the slot switch is looked at until a cartridge goes in. */
	if (gb_frame_seen && !gb.st.cart && !(reg_get(REG_CONTROL) & CTL_CART)) {
		u64 t0 = gettime();
		int in = 0;
		while (!in && ms_since(t0) < ms && !stopping) {
			usleep(50000);
			in = !!(reg_get(REG_CONTROL) & CTL_CART);
		}
		if (!in) { *st = gb.st; return 0; }
	}
	u8 ctl = reg_get(REG_CONTROL);
	reg_set(REG_CONTROL, ctl & ~CTL_NOIRQ);
	u64 t0 = gettime();
	while (ms_since(t0) < ms && !stopping) {
		LWP_MutexLock(lock);
		u32 level = IRQ_Disable();
		u64 tf = gettime();
		int inframe = 0, count = 0, last = -2;
		while (ticks_to_microsecs(diff_ticks(tf, gettime())) < 25000 && count < 40) {
			memset(rb, 0, 32); rb[30] = 0x80; ar_dma(1, 0x1d << 20, rb, 32);
			*(vu32 *)0xCC003000 = 0x2000;                           /* acknowledge the Player's interrupt */
			ar_dma(0, 0x1d << 20, rb, 32);
			u16 v = rb[29] << 8 | rb[31];
			if (!(v & 0x0555)) continue;
			if (v & 0x0100) {                                       /* a picture piece */
				ar_dma(0, 0x01100000, piece, 3840);
				if (piece[1] & 0x80) { inframe = 1; count = 0; last = -2; }
				if (inframe) {
					for (int i = 0; i < 960; i++) px[i] = piece[4 * i + 1] << 8 | piece[4 * i + 3];
					gbd_piece(&gb.dec, px, 960, last == count - 1);
					last = count++;
					if (gbd_done(&gb.dec)) { added += gb_picture(); gbd_reset(&gb.dec); }
				}
			}
			if (v & 0x0400) ar_dma(0, 0x01800000, av, 4096);       /* sound: not used, but taken */
			memset(rb, 0, 32); rb[30] = v >> 8; rb[31] = v; ar_dma(1, 0x1d << 20, rb, 32);
		}
		IRQ_Restore(level);
		LWP_MutexUnlock(lock);
		usleep(1000);
	}
	reg_set(REG_CONTROL, ctl | CTL_NOIRQ);
	memset(blk, 0, 32); blk[30] = 0x8A; blk[31] = 0xAA; gbp_dma(1, 0x1d, blk);
	if (gb_frame_seen && atomic_exchange(&gb_preparing, 0)) {
		char elapsed[24];
		log_info(DEVN_GBPLAYER, "reader ready after %s", fmt_time(elapsed, ms_since(gb_prepare_started)));
		gb_tries = 0;
	}
	*st = gb.st;
	return added;
}

