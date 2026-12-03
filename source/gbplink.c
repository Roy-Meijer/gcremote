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
 */
#include <gccore.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <ogc/timesupp.h>
#include "gbplink.h"
#include "gbpsio.h"

extern const u8 gba_mb_sio_gba[];
extern const u32 gba_mb_sio_gba_size;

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
static u32 dump_left, dump_sum;
static u64 last_use;
static struct { int known; u8 hdr[0xC0]; s32 rom; u32 save; } kept;   /* the last look at the cartridge */
char gbpl_note[96];

static u32 ms_since(u64 t0) { return (u32)ticks_to_millisecs(diff_ticks(t0, gettime())); }

void gbp_dma(int write, u32 reg, u8 *buf)
{
	if (lock == LWP_MUTEX_NULL) LWP_MutexInit(&lock, false);
	LWP_MutexLock(lock);
	/* not AR_Init: its expansion-ARAM probe writes into the Player's registers. The Player's own
	 * software sets the ARAM controller to 16 MB inside and a 16 MB expansion window (0x5B). */
	if (!ar_ready) { *(vu16 *)0xCC005012 = 0x5B; ar_ready = 1; }
	if (write) DCFlushRange(buf, 32);
	else DCInvalidateRange(buf, 32);
	/* as the Player's own software does: interrupts off, wait for the ARAM interrupt flag
	 * (DSP control bit 0x20), then acknowledge it; the DMA busy bit clears too early here */
	vu16 *const csr = (vu16 *)0xCC00500A;
	u32 level = IRQ_Disable();
	AR_StartDMA(write ? AR_MRAMTOARAM : AR_ARAMTOMRAM, (u32)buf, reg << 20, 32);
	u64 t0 = gettime();
	while (!(*csr & 0x20) && ticks_to_microsecs(diff_ticks(t0, gettime())) < 10000);
	*csr = *csr & ~0x88;                     /* writing the 0x20 back clears it; 0x80/0x08 are other flags */
	IRQ_Restore(level);
	if (!write) DCInvalidateRange(buf, 32);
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

/* waits until the GBA offers SIO_READY */
static int gba_sync(u32 ms)
{
	u64 t0 = gettime();
	do if (xchg(0) == SIO_READY) { lost = 0; return 0; } while (ms_since(t0) < ms);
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
		if (ms_since(t0) > 8000) { snprintf(gbpl_note, sizeof(gbpl_note), "no multiboot answer (last %08x)", (unsigned)r); return -1; }
		usleep(20000);
	}
	if ((xchg(0x6102) >> 16) != 0x7202) { snprintf(gbpl_note, sizeof(gbpl_note), "no recognition"); return -1; }
	for (i = 0; i < 0xC0; i += 2) xchg(byte_at(i) | byte_at(i + 1) << 8);
	xchg(0x6200);
	xchg(0x6202);
	const u32 pp = 0xD1;                                            /* palette: fixed colour */
	t0 = gettime();
	do r = xchg(0x6300 | pp); while ((r >> 24) != 0x73 && ms_since(t0) < 1000);
	if ((r >> 24) != 0x73) { snprintf(gbpl_note, sizeof(gbpl_note), "no client data (%08x)", (unsigned)r); return -1; }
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
	if (gba_sync(8000))                                             /* the BIOS finishes its logo first */ { snprintf(gbpl_note, sizeof(gbpl_note), "program did not start (crc %04x, got %08x)", (unsigned)(c & 0xFFFF), (unsigned)r); return -1; }
	return 0;
}

static void keys(u8 held) { memset(blk, 0, 32); blk[31] = held; gbp_dma(1, REG_KEYS, blk); }

static void zone_off(void)
{
	reg_set(REG_CONTROL, (reg_get(REG_CONTROL) & ~(CTL_POWER | CTL_RUN)) | CTL_NOIRQ);
	powered = booted = 0;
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
	snprintf(gbpl_note, sizeof(gbpl_note), restarted ? "program stopped answering, started again" : "program running");
	restarted = 0;
	return 0;
}

int gbpl_find(void)
{
	if (stopping) return -1;
	if (!present()) { booted = boot_failed = gb_cart = 0; kept.known = 0; return -1; }
	u8 ctl = reg_get(REG_CONTROL);
	if (!powered && (ctl & (CTL_POWER | CTL_RUN))) zone_off();      /* left on by the program before us */
	if (!(ctl & CTL_CART)) {
		if (powered) zone_off();
		boot_failed = gb_cart = 0;
		kept.known = 0;
		snprintf(gbpl_note, sizeof(gbpl_note), "no cartridge");
		return -1;
	}
	if (powered && ms_since(last_use) > IDLE_MS) zone_off();
	int r = gb_cart ? -1 : kept.known ? 0 : wake();
	if (gb_cart) snprintf(gbpl_note, sizeof(gbpl_note), "a Game Boy cartridge: not supported yet");
	return r;
}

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
	memcpy(kept.hdr, hdr, 0xC0);
	kept.rom = *romsize;
	kept.save = *savesize;
	kept.known = 1;
	return *romsize < 0 ? 1 : 0;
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

int gbpl_dump_begin(const u8 *hdr)
{
	u8 now[0xC0];
	s32 rom;
	u32 save;
	int r = live_info(now, &rom, &save);
	if (r) return r;
	if (memcmp(now, hdr, 0xC0)) return 1;
	if (command(SIO_DUMP, 2000)) return -1;
	dump_left = rom;
	dump_sum = 0;
	return 0;
}

int gbpl_dump_next(u8 *buf, u32 n)
{
	for (u32 i = 0; i < n; i += 4) {
		u32 w = xchg(0);
		dump_sum += w;
		buf[i] = w; buf[i + 1] = w >> 8; buf[i + 2] = w >> 16; buf[i + 3] = w >> 24;
	}
	dump_left -= n;
	if (!dump_left && xchg(0) != dump_sum) return -1;
	return lost ? -1 : 0;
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
	if (memcmp(now, hdr, 0xC0) || save != size) return 1;
	if (gba_sync(1000)) return -1;
	xchg(SIO_CMD | (buf ? SIO_SAVE_WRITE : SIO_SAVE_CLEAR));
	if (buf) for (u32 i = 0; i < size; i += 4) xchg(buf[i] | buf[i + 1] << 8 | buf[i + 2] << 16 | (u32)buf[i + 3] << 24);
	if (lost || gba_sync(30000)) return -1;
	return xchg(0) == 0 ? 0 : -1;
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
