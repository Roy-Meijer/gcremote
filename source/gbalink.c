/*
 * gbalink.c - the GameCube side of the link cable protocol, after FIX94's GBA Link Cable Dumper
 * (MIT, Copyright (C) 2016 FIX94). The payload in gba/ is sent with the BIOS multiboot handshake.
 */
#include <gccore.h>
#include <string.h>
#include <unistd.h>
#include <ogc/timesupp.h>
#include "gbalink.h"

extern const u8 gba_mb_gba[];
extern const u32 gba_mb_gba_size;

#define SI_DELAY   50            /* microseconds between transfers: the lowest that is safe */
#define RUNNING    0x20          /* JOYSTAT flag set by our payload */
#define BIOS_READY 0x10          /* JOYSTAT flag of the BIOS waiting for a multiboot program */

static u8 cmd[32] ATTRIBUTE_ALIGN(32), res[32] ATTRIBUTE_ALIGN(32);
static volatile u32 done, type_val;

static u32 ms_since(u64 t0) { return (u32)ticks_to_millisecs(diff_ticks(t0, gettime())); }

static void xfer_cb(s32 chan, u32 ret) { done = 1; }
static void type_cb(s32 chan, u32 val) { type_val = val | 0x80000000; }

static int xfer(int chn, int out, int in)
{
	done = 0;
	SI_Transfer(chn, cmd, out, res, in, xfer_cb, SI_DELAY);
	u64 t0 = gettime();
	while (!done) if (ms_since(t0) > 100) return -1;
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

/* the header the BIOS checks: the Nintendo logo and the complement of 0xA0..0xBC */
static const u8 logo[156] = {
	0x24,0xFF,0xAE,0x51,0x69,0x9A,0xA2,0x21,0x3D,0x84,0x82,0x0A,0x84,0xE4,0x09,0xAD,0x11,0x24,0x8B,0x98,0xC0,0x81,0x7F,0x21,0xA3,0x52,
	0xBE,0x19,0x93,0x09,0xCE,0x20,0x10,0x46,0x4A,0x4A,0xF8,0x27,0x31,0xEC,0x58,0xC7,0xE8,0x33,0x82,0xE3,0xCE,0xBF,0x85,0xF4,0xDF,0x94,
	0xCE,0x4B,0x09,0xC1,0x94,0x56,0x8A,0xC0,0x13,0x72,0xA7,0xFC,0x9F,0x84,0x4D,0x73,0xA3,0xCA,0x9A,0x61,0x58,0x97,0xA3,0x27,0xFC,0x03,
	0x98,0x76,0x23,0x1D,0xC7,0x61,0x03,0x04,0xAE,0x56,0xBF,0x38,0x84,0x00,0x40,0xA7,0x0E,0xFD,0xFF,0x52,0xFE,0x03,0x6F,0x95,0x30,0xF1,
	0x97,0xFB,0xC0,0x85,0x60,0xD6,0x80,0x25,0xA9,0x63,0xBE,0x03,0x01,0x4E,0x38,0xE2,0xF9,0xA2,0x34,0xFF,0xBB,0x3E,0x03,0x44,0x78,0x00,
	0x90,0xCB,0x88,0x11,0x3A,0x94,0x65,0xC0,0x7C,0x63,0x87,0xF0,0x3C,0xAF,0xD6,0x25,0xE4,0x8B,0x38,0x0A,0xAC,0x72,0x21,0xD4,0xF8,0x07 };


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
	memcpy(hdr + 4, logo, sizeof(logo));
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

int gbal_find(void)
{
	for (int chn = 1; chn < 4; chn++) {
		u32 t = 0;
		for (int tries = 0; tries < 5; tries++) {
			type_val = 0;
			SI_GetTypeAsync(chn, type_cb);
			u64 t0 = gettime();
			while (!type_val && ms_since(t0) < 100);
			t = type_val & 0x7FFFFFFF;
			if (type_val && t != 0x80 && !(t & 8)) break;
			t = 0;
		}
		if (!(t & SI_GBA)) continue;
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
	u32 v, rom, save;
	if (recv_num(chn, &v) || v) return -1;                      /* 0: idle, and this read starts it */
	if (wait_num(chn, 0, 10000, &rom) || send_num(chn, 0) || recv_num(chn, &save) || send_num(chn, 0)) return -1;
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
	int r = info(chn, hdr, romsize, savesize);
	if (r) return r;
	return command(chn, 0);
}

static int same_cart(int chn, const u8 *hdr, u32 *savesize)
{
	u8 now[0xC0];
	s32 rom;
	int r = info(chn, now, &rom, savesize);
	if (r) return r;
	if (memcmp(now, hdr, 0xC0)) { command(chn, 0); return 1; }
	return 0;
}

int gbal_dump_begin(int chn, const u8 *hdr)
{
	u32 save;
	int r = same_cart(chn, hdr, &save);
	return r ? r : command(chn, 1);
}

int gbal_dump_next(int chn, u8 *buf, u32 n)
{
	for (u32 i = 0; i < n; i += 4) if (recv_raw(chn, buf + i)) return -1;
	return 0;
}

int gbal_save_read(int chn, const u8 *hdr, u8 *buf, u32 size)
{
	u32 save;
	int r = same_cart(chn, hdr, &save);
	if (r) return r;
	if (save != size) { command(chn, 0); return 1; }
	if (command(chn, 2) || wait_num(chn, size, 15000, NULL) || send_num(chn, 0)) return -1;
	return gbal_dump_next(chn, buf, size);
}

int gbal_save_write(int chn, const u8 *hdr, const u8 *buf, u32 size)
{
	u32 save;
	int r = same_cart(chn, hdr, &save);
	if (r) return r;
	if (save != size) { command(chn, 0); return 1; }
	if (command(chn, buf ? 3 : 4) || wait_num(chn, size, 15000, NULL)) return -1;
	for (u32 i = 0; buf && i < size; i += 4) if (send_raw(chn, buf + i)) return -1;
	u64 t0 = gettime();
	u32 v = 1;
	while (v) {                                                   /* writing flash takes a while */
		if (recv_num(chn, &v) || ms_since(t0) > 60000) return -1;
	}
	return send_num(chn, 0);
}

int gbal_bios(int chn, u8 *buf)
{
	if (command(chn, 5)) return -1;
	return gbal_dump_next(chn, buf, 0x4000);
}
