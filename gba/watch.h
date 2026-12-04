/*
 * watch.h - waiting for a cartridge at any time (pure logic, no hardware: used by gba/main.c on the GBA and by
 * tests/fakegba.c on the Linux build, so the tests exercise the same rules).
 *
 * About once per second the GBA reads the cartridge header twice (WATCH_LEN bytes at 0x08000000, a frame apart) and
 * gives both reads to watch_tick. A read pair counts only when it is a valid GBA header (Nintendo logo, header
 * checksum) AND both reads are equal; a cartridge that is being pushed in shows garbage or changing bytes, and that
 * never counts. Nothing is reported or measured until two consecutive pairs agree:
 *   WS_WAIT     no cartridge
 *   WS_SEEN     one stable pair: the candidate
 *   WS_READING  a second equal pair: the caller measures the cartridge (watch_found says how it went)
 *   WS_FOUND    the cartridge is reported to the console
 *   WS_REMOVED  it was reported, then went (two bad pairs in a row; watch_verify sooner); like WS_WAIT
 * The cartridge slot is only ever read here.
 */
#ifndef WATCH_H
#define WATCH_H
#include <stdint.h>
#include <string.h>

#define WATCH_LEN 0xC0

enum { WS_WAIT, WS_SEEN, WS_READING, WS_FOUND, WS_REMOVED };
enum { WE_NONE, WE_READING, WE_REMOVED, WE_BOUNCE };           /* what a tick did: measure now / reported cartridge went / a candidate vanished */

typedef struct {
	uint8_t state;
	uint8_t miss;                                              /* bad pairs in a row while WS_FOUND */
	uint8_t cand[WATCH_LEN];
	uint8_t hdr[WATCH_LEN];                                    /* the reported cartridge's header */
} watch_t;

/* the header the BIOS checks (also used by the console to send the payload): the Nintendo logo at 0x04 */
static const uint8_t watch_logo[156] = {
	0x24,0xFF,0xAE,0x51,0x69,0x9A,0xA2,0x21,0x3D,0x84,0x82,0x0A,0x84,0xE4,0x09,0xAD,0x11,0x24,0x8B,0x98,0xC0,0x81,0x7F,0x21,0xA3,0x52,
	0xBE,0x19,0x93,0x09,0xCE,0x20,0x10,0x46,0x4A,0x4A,0xF8,0x27,0x31,0xEC,0x58,0xC7,0xE8,0x33,0x82,0xE3,0xCE,0xBF,0x85,0xF4,0xDF,0x94,
	0xCE,0x4B,0x09,0xC1,0x94,0x56,0x8A,0xC0,0x13,0x72,0xA7,0xFC,0x9F,0x84,0x4D,0x73,0xA3,0xCA,0x9A,0x61,0x58,0x97,0xA3,0x27,0xFC,0x03,
	0x98,0x76,0x23,0x1D,0xC7,0x61,0x03,0x04,0xAE,0x56,0xBF,0x38,0x84,0x00,0x40,0xA7,0x0E,0xFD,0xFF,0x52,0xFE,0x03,0x6F,0x95,0x30,0xF1,
	0x97,0xFB,0xC0,0x85,0x60,0xD6,0x80,0x25,0xA9,0x63,0xBE,0x03,0x01,0x4E,0x38,0xE2,0xF9,0xA2,0x34,0xFF,0xBB,0x3E,0x03,0x44,0x78,0x00,
	0x90,0xCB,0x88,0x11,0x3A,0x94,0x65,0xC0,0x7C,0x63,0x87,0xF0,0x3C,0xAF,0xD6,0x25,0xE4,0x8B,0x38,0x0A,0xAC,0x72,0x21,0xD4,0xF8,0x07 };

/* the header checksum: the complement of 0xA0..0xBC (0xBD holds -(sum + 0x19)) */
static inline uint8_t watch_checksum(const uint8_t *h)
{
	uint8_t sum = 0;
	for (int i = 0xA0; i < 0xBD; i++) sum += h[i];
	return (uint8_t)-(sum + 0x19);
}

/* a real GBA cartridge header: logo and checksum right */
static inline int watch_header_ok(const uint8_t *h)
{
	return !memcmp(h + 4, watch_logo, sizeof(watch_logo)) && h[0xBD] == watch_checksum(h);
}

/* a pair of reads is stable: valid, and both reads the same */
static inline int watch_stable(const uint8_t *a, const uint8_t *b)
{
	return watch_header_ok(a) && !memcmp(a, b, WATCH_LEN);
}

static inline void watch_init(watch_t *w) { memset(w, 0, sizeof(*w)); w->state = WS_WAIT; }

/* one check (about once per second) with two reads of the header; returns a WE_ code */
static inline int watch_tick(watch_t *w, const uint8_t *a, const uint8_t *b)
{
	int ok = watch_stable(a, b);
	switch (w->state) {
	case WS_WAIT:
	case WS_REMOVED:
		if (ok) { memcpy(w->cand, a, WATCH_LEN); w->state = WS_SEEN; }
		break;
	case WS_SEEN:
		if (ok && !memcmp(a, w->cand, WATCH_LEN)) { w->state = WS_READING; return WE_READING; }
		if (ok) memcpy(w->cand, a, WATCH_LEN);                 /* a different cartridge: start counting again */
		else { w->state = WS_WAIT; return WE_BOUNCE; }
		break;
	case WS_FOUND:
		if (ok && !memcmp(a, w->hdr, WATCH_LEN)) { w->miss = 0; break; }
		if (++w->miss >= 2) { w->state = WS_REMOVED; w->miss = 0; return WE_REMOVED; }
		break;
	}
	return WE_NONE;
}

/* the caller measured the cartridge after WE_READING: ok = it is still there and was measured */
static inline void watch_found(watch_t *w, int ok)
{
	if (w->state != WS_READING) return;
	if (ok) { memcpy(w->hdr, w->cand, WATCH_LEN); w->miss = 0; w->state = WS_FOUND; }
	else w->state = WS_WAIT;
}

/* before the console is told about the cartridge (and so before anything is read or written through it): a pair of reads
 * now must match the reported one, else it is treated as gone at once (the idle checks then start over).
 * 1 = still there, 0 = no reported cartridge, -1 = it has just gone */
static inline int watch_verify(watch_t *w, const uint8_t *a, const uint8_t *b)
{
	if (w->state != WS_FOUND) return 0;
	if (watch_stable(a, b) && !memcmp(a, w->hdr, WATCH_LEN)) return 1;
	w->state = WS_REMOVED;
	w->miss = 0;
	return -1;
}
#endif
