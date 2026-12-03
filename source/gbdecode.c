/*
 * gbdecode.c - see gbdecode.h. A line is 160 pixels: 8 ruler pixels (colours 0 0 2 2 1 1 3 3, which
 * also tell the four colours), then 19 tiles of 8 pixels with 40 bytes in all:
 * $0F $33, y, seq lo, seq hi, 32 data bytes, sum1, sum2, ~y.
 */
#include <string.h>
#include "gbdecode.h"

void gbd_reset(gbd_t *g)
{
	memset(g, 0, sizeof(*g));
	g->seq = 0xFFFE;
}

static int line_ok(const uint8_t *b)
{
	uint8_t s1 = 0, s2 = 0;
	if (b[0] != 0x0F || b[1] != 0x33 || b[2] >= 72 || b[39] != (uint8_t)~b[2]) return 0;
	for (int i = 2; i < 37; i++) { s1 += b[i]; s2 += s1; }
	return b[37] == s1 && b[38] == s2;
}

static int decode_at(const uint16_t *p, uint8_t *b)
{
	uint16_t c[4];
	for (int i = 0; i < 8; i += 2)
		if ((p[i] ^ p[i + 1]) & 0x7FFF) return 0;
	c[0] = p[0] & 0x7FFF; c[2] = p[2] & 0x7FFF; c[1] = p[4] & 0x7FFF; c[3] = p[6] & 0x7FFF;
	for (int i = 0; i < 4; i++)
		for (int j = i + 1; j < 4; j++)
			if (c[i] == c[j]) return 0;
	for (int t = 0; t < 20; t++) {
		uint8_t lo = 0, hi = 0;
		for (int x = 0; x < 8; x++) {
			uint16_t v = p[t * 8 + x] & 0x7FFF;
			int k = v == c[0] ? 0 : v == c[1] ? 1 : v == c[2] ? 2 : v == c[3] ? 3 : -1;
			if (k < 0) return 0;
			lo = lo << 1 | (k & 1);
			hi = hi << 1 | (k >> 1);
		}
		b[2 * t] = lo;
		b[2 * t + 1] = hi;
	}
	return line_ok(b);
}

static void take(gbd_t *g, const uint8_t *b)
{
	int y = b[2], bit = 1 << (y & 7);
	uint16_t seq = b[3] | b[4] << 8;
	if (seq != g->seq) {                                    /* the picture moved on */
		memset(g->have, 0, sizeof(g->have));
		g->lines = 0;
		g->seq = seq;
	}
	if (g->have[y >> 3] & bit) return;
	memcpy(y < 64 ? g->block + y * 32 : g->info + (y - 64) * 32, b + 5, 32);
	g->have[y >> 3] |= bit;
	g->lines++;
}

/* lines that start before 'starts' (in the joined part: only those that begin in the old piece) */
static void scan(gbd_t *g, const uint16_t *px, int n, int starts)
{
	uint8_t b[40];
	for (int i = 0; i + GBD_LINE_PX <= n && i < starts; ) {
		if (((px[i] ^ px[i + 1]) & 0x7FFF) || !((px[i] ^ px[i + 2]) & 0x7FFF) || !decode_at(px + i, b)) {
			i++;
			continue;
		}
		take(g, b);
		i += GBD_LINE_PX;
	}
}

void gbd_piece(gbd_t *g, const uint16_t *px, int n, int follows)
{
	if (follows && g->ntail) {
		uint16_t join[2 * GBD_LINE_PX];
		int m = n < GBD_LINE_PX ? n : GBD_LINE_PX;
		memcpy(join, g->tail, g->ntail * 2);
		memcpy(join + g->ntail, px, m * 2);
		scan(g, join, g->ntail + m, g->ntail);
	}
	scan(g, px, n, n);
	g->ntail = n < GBD_LINE_PX ? n : GBD_LINE_PX;
	memcpy(g->tail, px + n - g->ntail, g->ntail * 2);
}

int gbd_done(const gbd_t *g)
{
	return g->lines == 72 && g->info[0] == 'G' && g->info[1] == 4 && (g->info[4] | g->info[5] << 8) == g->seq;
}
