/*
 * gbdecode.h - reads gb/gbdump.asm's picture out of the Game Boy Player's picture pieces.
 * A picture is 72 lines: 64 with a 2 KB block, 8 with 256 bytes of information (with the block's
 * two sums, checked by the caller).
 */
#ifndef GBDECODE_H
#define GBDECODE_H
#include <stdint.h>

#define GBD_LINE_PX 160

typedef struct {
	uint16_t seq;                    /* the picture being collected */
	uint8_t have[9];                 /* one bit per line */
	int lines;
	uint8_t block[2048];             /* lines 0-63 */
	uint8_t info[256];               /* lines 64-71 */
	uint16_t tail[GBD_LINE_PX];      /* end of the previous piece */
	int ntail;
} gbd_t;

void gbd_reset(gbd_t *g);
/* one piece of pixels (bit 15 ignored); follows = 1 if it directly follows the last piece */
void gbd_piece(gbd_t *g, const uint16_t *px, int n, int follows);
/* 1 when all 72 lines are in; the next picture then starts with gbd_reset */
int gbd_done(const gbd_t *g);

#endif
