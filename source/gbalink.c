/*
 * gbalink.c - the GameCube side of the link cable protocol, after FIX94's GBA Link Cable Dumper
 * (MIT, Copyright (C) 2016 FIX94). The payload in gba/ is sent with the BIOS multiboot handshake.
 */
#include <gccore.h>
#include <string.h>
#include <unistd.h>
#include <ogc/timesupp.h>
#include "gbalink.h"
#include "../gba/watch.h"      /* watch_logo: the header the BIOS checks */
#include "gbpsio.h"           /* SAVE_SIZE_UNCLEAR */

extern const u8 gba_mb_gba[];
extern const u32 gba_mb_gba_size;

#define SI_DELAY   50            /* microseconds between transfers: the lowest that is safe */
#define RUNNING    0x20          /* JOYSTAT flag set by our payload */
#define BIOS_READY 0x10          /* JOYSTAT flag of the BIOS waiting for a multiboot program */
#define CART_BUSY  0x10          /* JOYSTAT flag of our payload (RUNNING is set too): it is reading a new cartridge, ask again later */
#define JOY_TRANS  0x08          /* JOYSTAT: the GBA put a word in JOYTR that was not read yet */
#define JOY_RECV   0x02          /* JOYSTAT: a word written to the GBA that it did not take yet */

static u8 cmd[32] ATTRIBUTE_ALIGN(32), res[32] ATTRIBUTE_ALIGN(32);
static char why[64];                                          /* where the last exchange gave up (gbal_why) */
#define GIVE_UP(...) do { snprintf(why, sizeof(why), __VA_ARGS__); return -1; } while (0)
const char *gbal_why(void) { return why; }
static volatile u32 done, err, type_val[4];

static u32 ms_since(u64 t0) { return (u32)ticks_to_millisecs(diff_ticks(t0, gettime())); }

static void xfer_cb(s32 chan, u32 ret) { err = ret; done = 1; }
static void type_cb(s32 chan, u32 val) { type_val[chan] = val | 0x80000000; }

/* One exchange. SI_Transfer refuses it while the port has another one waiting: PAD_ScanPads asks every port without a
 * controller for its type once it was quiet for 50 ms (console, 6 Dec: half of the save changes over the cable failed
 * at their first exchange). A refused exchange, or one the GBA did not answer, did not reach it: it is tried again */
#define XFER_PATIENCE_MS 300   /* was 100: the worker runs below the network threads (priority 20 against 50), a long encryption step made the exchange give up (needs a console test) */
static int xfer(int chn, int out, int in)
{
	u64 t0 = gettime();
	for (;;) {
		done = 0;
		if (SI_Transfer(chn, cmd, out, res, in, xfer_cb, SI_DELAY)) {
			while (!done) if (ms_since(t0) > XFER_PATIENCE_MS) GIVE_UP("no answer on the controller port");
			if (!(err & SI_ERROR_NO_RESPONSE)) break;
		}
		if (ms_since(t0) > XFER_PATIENCE_MS) GIVE_UP(done ? "no answer on the controller port" : "the controller port stayed busy");
	}
	if (err) GIVE_UP("transfer error 0x%X", (unsigned)err);
	return 0;
}

static int status(int chn) { cmd[0] = 0x00; return xfer(chn, 1, 3) ? -1 : res[2]; }
static int reset(int chn) { cmd[0] = 0xFF; return xfer(chn, 1, 3) ? -1 : res[2]; }

/* JOY read: 4 bytes as they lie in GBA memory */
static int recv_raw(int chn, u8 *out)
{
	memset(res, 0, 8);
	cmd[0] = 0x14;
	if (xfer(chn, 1, 5)) return -1;
	memcpy(out, res, 4);
	return 0;
}

static int recv_num(int chn, u32 *v)
{
	u8 b[4];
	if (recv_raw(chn, b)) return -1;
	*v = b[0] | b[1] << 8 | b[2] << 16 | (u32)b[3] << 24;
	return 0;
}

static int send_raw(int chn, const u8 *b)
{
	cmd[0] = 0x15;
	memcpy(cmd + 1, b, 4);
	return xfer(chn, 5, 1);
}

static int send_num(int chn, u32 v)
{
	u8 b[4] = { v, v >> 8, v >> 16, v >> 24 };
	return send_raw(chn, b);
}

/* waits until the GBA puts `want` (or anything not 0 when want is 0) in its send register */
static int wait_num(int chn, u32 want, u32 ms, u32 *got)
{
	u64 t0 = gettime();
	u32 v;
	do {
		if (recv_num(chn, &v)) return -1;
		if (want ? v == want : v != 0) { if (got) *got = v; return 0; }
	} while (ms_since(t0) < ms);
	return -1;
}

static u32 crc_step(u32 crc, u32 val)
{
	for (int i = 0; i < 32; i++) {
		if ((crc ^ val) & 1) crc = (crc >> 1) ^ 0xa1c1;
		else crc >>= 1;
		val >>= 1;
	}
	return crc;
}

static u32 calc_key(u32 size)
{
	size = (size - 0x200) >> 3;
	u32 r1 = (size & 0x3F80) << 1;
	r1 |= (size & 0x4000) << 2;
	r1 |= size & 0x7F;
	r1 |= 0x380000;
	u32 r2 = r1;
	r1 = r2 >> 16;
	u32 r3 = (r2 >> 8) + r1 + r2;
	r3 <<= 24;
	r3 |= r2;
	r3 |= 0x80808080;
	const char *k = (r3 & 0x200) == 0 ? "Kawa" : "sedo";
	return ((r3 & 0xFF) ^ k[0]) << 24 | (((r3 >> 8) & 0xFF) ^ k[1]) << 16 | (((r3 >> 16) & 0xFF) ^ k[2]) << 8 | (((r3 >> 24) & 0xFF) ^ k[3]);
}

/* the BIOS multiboot handshake: key exchange, header, encrypted body, CRC */
static int send_payload(int chn)
{
	u32 size = (gba_mb_gba_size + 7) & ~7, i, raw;
	u32 key = calc_key(size), crc = 0x15a0;
	if (recv_num(chn, &raw)) return -1;
	u32 session = raw ^ 0x6F646573;                             /* the BIOS's session key, "sedo" scrambled */
	if (send_num(chn, __builtin_bswap32(key))) return -1;
	u8 hdr[0xC0];
	memcpy(hdr, gba_mb_gba, sizeof(hdr));
	memcpy(hdr + 4, watch_logo, sizeof(watch_logo));
	hdr[0xB2] = 0x96;
	u8 sum = 0;
	for (i = 0xA0; i < 0xBD; i++) sum += hdr[i];
	hdr[0xBD] = -(sum + 0x19);
	for (i = 0; i < 0xC0; i += 4) if (send_raw(chn, hdr + i)) return -1;
	for (i = 0xC0; i < size; i += 4) {
		u32 w = 0;
		for (int k = 3; k >= 0; k--) w = w << 8 | (i + k < gba_mb_gba_size ? gba_mb_gba[i + k] : 0);
		crc = crc_step(crc, w);
		session = session * 0x6177614B + 1;
		w ^= session;
		w ^= ~(i + (0x20 << 20)) + 1;
		w ^= 0x20796220;
		if (send_num(chn, w)) return -1;
	}
	crc |= size << 16;
	session = session * 0x6177614B + 1;
	crc ^= session;
	crc ^= ~(i + (0x20 << 20)) + 1;
	crc ^= 0x20796220;
	if (send_num(chn, crc) || recv_num(chn, &raw)) return -1;
	u64 t0 = gettime();
	while (ms_since(t0) < 3000) { int st = status(chn); if (st >= 0 && (st & RUNNING)) return 0; }
	return -1;
}

int gbal_find(int *seen)
{
	*seen = -1;
	for (int chn = 1; chn < 4; chn++) {
		type_val[chn] = 0;
		SI_GetTypeAsync(chn, type_cb);
		u64 check = gettime();
		while (!type_val[chn] && ms_since(check) < 100) usleep(1000);
		u32 t = type_val[chn] & 0x7FFFFFFF;
		if (t & (SI_ERROR_BUSY | SI_ERROR_NO_RESPONSE)) continue;
		if (!(t & SI_GBA)) continue;
		if (*seen < 0) *seen = chn;
		int st = status(chn);
		if (st >= 0 && (st & RUNNING)) return chn;
		u64 t0 = gettime();
		while ((st = reset(chn), st = status(chn)) >= 0 && !(st & BIOS_READY) && ms_since(t0) < 1000);
		if (st < 0 || !(st & BIOS_READY)) continue;
		if (!send_payload(chn)) return chn;
	}
	return -1;
}

/* asks for size, save size and header; the GBA then waits for a command */
static int info(int chn, u8 *hdr, s32 *romsize, u32 *savesize)
{
	u32 v = 1, rom = 0, save;
	/* 0: idle, and this read starts it. After a ROM part in which the GameCube took a word twice (it does not wait for the
	 * GBA there), the GBA still waits for one more read: this read gives it that, and a moment later it is idle (console,
	 * 6 Dec: a 16 MiB copy over the cable stopped after 3 MiB). One that ran one ahead was started by the last read and
	 * offers the ROM size already: that is taken as this read's answer */
	for (int k = 0; k < 4 && v; k++) {
		if (k) usleep(2000);
		if (recv_num(chn, &v)) return -1;
		if (k && (v == 0xFFFFFFFF || (v >= (1u << 20) && v <= (32u << 20) && !(v & (v - 1))))) { rom = v; break; }
	}
	if (!rom && v) GIVE_UP("not idle: it offered 0x%08X", (unsigned)v);
	if (!rom && wait_num(chn, 0, 10000, &rom)) GIVE_UP("no cartridge size within 10 s");
	if (send_num(chn, 0) || recv_num(chn, &save) || send_num(chn, 0)) return -1;
	*romsize = (s32)rom;
	*savesize = save;
	if (rom == 0xFFFFFFFF) return 1;
	for (int i = 0; i < 0xC0; i += 4) if (recv_raw(chn, hdr + i)) return -1;
	return 0;
}

static int command(int chn, u32 c)
{
	if (send_num(chn, c)) return -1;
	usleep(c ? 1000000 : 100000);                               /* let the GBA get ready */
	return 0;
}

int gbal_info(int chn, u8 *hdr, s32 *romsize, u32 *savesize)
{
	int st = status(chn);
	if (st < 0) return -1;
	if (st & CART_BUSY) return 2;                               /* a cartridge was just seen and is being measured: not reported yet */
	int r = info(chn, hdr, romsize, savesize);
	if (r) return r;
	return command(chn, 0);
}

static int same_cart(int chn, const u8 *hdr, u32 *savesize)
{
	why[0] = 0;                                                 /* every exchange about a cartridge starts here */
	u8 now[0xC0];
	s32 rom;
	int r = info(chn, now, &rom, savesize);
	if (r) return r;
	if (memcmp(now, hdr, 0xC0)) { command(chn, 0); return 1; }
	return 0;
}

#define RANGE_FLAG 0x80000000u    /* the GBA's answer before a part of the ROM: this flag and the length it sends */

/* A save or the BIOS word by word, each read only once the GBA has put it there (JOY_TRANS). Without that the GameCube
 * takes the words without waiting, and a GBA busy with its screen for a moment has a word read twice */
static int recv_words(int chn, u8 *buf, u32 n)
{
	for (u32 i = 0; i < n; i += 4) {
		u64 t0 = gettime();
		int st;
		while ((st = status(chn)) >= 0 && !(st & JOY_TRANS)) if (ms_since(t0) > 2000) GIVE_UP("word %u not offered within 2 s", (unsigned)i / 4);
		if (st < 0 || recv_raw(chn, buf + i)) return -1;
	}
	return 0;
}

/* a save word by word, each sent only once the GBA has taken the one before (JOY_RECV), so none is lost */
static int send_words(int chn, const u8 *buf, u32 n)
{
	for (u32 i = 0; i < n; i += 4) {
		u64 t0 = gettime();
		int st;
		while ((st = status(chn)) >= 0 && (st & JOY_RECV)) if (ms_since(t0) > 2000) GIVE_UP("word %u not taken within 2 s", (unsigned)i / 4);
		if (st < 0 || send_raw(chn, buf + i)) return -1;
	}
	return 0;
}

/* n bytes of the ROM at off (both multiples of 4): 0, 1 another or no cartridge, -1 no answer, -2 the checks did not
 * match (the GameCube takes a word about every 100 us without waiting, so a slow GBA can lose or double one) */
int gbal_read(int chn, const u8 *hdr, u32 off, u8 *buf, u32 n)
{
	u32 save, got, ga, gb;
	int r = same_cart(chn, hdr, &save);
	if (r) return r;
	if (send_num(chn, 1) || send_num(chn, off) || send_num(chn, n)) return -1;
	if (wait_num(chn, 0, 5000, &got)) GIVE_UP("the part was not offered within 5 s");
	if (send_num(chn, 0)) return -1;
	u32 len = got & ~RANGE_FLAG, a = 0, b = 0;
	if (!(got & RANGE_FLAG) || len > n) GIVE_UP("out of step: it offered 0x%08X", (unsigned)got);
	for (u32 i = 0; i < len; i += 4) {
		if (recv_raw(chn, buf + i)) return -1;
		u32 w = buf[i] | buf[i + 1] << 8 | buf[i + 2] << 16 | (u32)buf[i + 3] << 24;
		a += w; b += a;
	}
	if (recv_num(chn, &ga) || recv_num(chn, &gb)) return -1;
	if (len != n) return 1;
	return ga == a && gb == b ? 0 : -2;
}

int gbal_save_read(int chn, const u8 *hdr, u8 *buf, u32 size)
{
	u32 save;
	int r = same_cart(chn, hdr, &save);
	if (r) return r;
	if ((save & ~SAVE_SIZE_UNCLEAR) != size) { command(chn, 0); return 1; }
	if (command(chn, 2)) return -1;
	if (wait_num(chn, size, 15000, NULL)) GIVE_UP("the save was not offered within 15 s");
	if (send_num(chn, 0)) return -1;
	return recv_words(chn, buf, size);
}

int gbal_save_write(int chn, const u8 *hdr, const u8 *buf, u32 size)
{
	u32 save;
	int r = same_cart(chn, hdr, &save);
	if (r) return r;
	if ((save & ~SAVE_SIZE_UNCLEAR) != size) { command(chn, 0); return 1; }
	if (command(chn, buf ? 3 : 4)) return -1;
	if (wait_num(chn, size, 15000, NULL)) GIVE_UP("not ready for the save within 15 s");
	if (buf && send_words(chn, buf, size)) return -1;
	u64 t0 = gettime();
	u32 v = 1;
	while (v) {                                                   /* writing flash takes a while */
		if (recv_num(chn, &v)) return -1;
		if (ms_since(t0) > 60000) GIVE_UP("the save was not written within 60 s");
	}
	return send_num(chn, 0);
}

/* names the size of an EEPROM save whose data does not show it (SAVE_SIZE_UNCLEAR): 0 when the GBA now has it */
int gbal_save_size(int chn, const u8 *hdr, u32 size)
{
	u32 save;
	int r = same_cart(chn, hdr, &save);
	if (r) return r;
	if (send_num(chn, 6) || send_num(chn, size)) return -1;
	usleep(100000);
	if ((r = same_cart(chn, hdr, &save))) return r;
	if (command(chn, 0)) return -1;
	return (save & ~SAVE_SIZE_UNCLEAR) == size ? 0 : 1;
}

int gbal_bios(int chn, u8 *buf)
{
	if (command(chn, 5)) return -1;
	return recv_words(chn, buf, 0x4000);
}
