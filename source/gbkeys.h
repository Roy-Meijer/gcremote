/*
 * gbkeys.h - the key values that carry one block of a save to the Game Boy program (gb/gbdump.asm, write_mode),
 * and the buttons that say a block came in (part).
 * The key register: bits 0-3 are the data nibble (A B Select Start), bit 4 the clock, which changes at every step.
 * Steps: GB_PREAMBLE times $F, the sync $5 $A $3 $C, block, ~block, n, ~n (n * 16 bytes follow), then the bytes,
 * high nibble first. Plain C, also used by gb/emutest to test the real encoder against the emulated Game Boy.
 */
#ifndef GBKEYS_H
#define GBKEYS_H

#define GB_KEYS_WRITE 0xA5          /* held until the Game Boy answers with an info picture in state 7 */
#define GB_PREAMBLE   1500          /* steps: longer than the ready picture stays up */
/* held while a block is shown: the GameCube has block seq, the reader shows the next one at once. Start always, A and B
 * the number mod 4, Select for a save block (seq bit 15): two blocks in a row never have the same buttons */
#define GB_KEY_HAVE(seq) (0x8u | ((seq) & 3u) | (((seq) >> 13) & 4u))

/* steps of one block of len bytes (a multiple of 16) */
static inline unsigned gb_steps(unsigned len) { return GB_PREAMBLE + 4 + 8 + len * 2; }

/* the key register value of step i of a block; steps after the data (to fill a block up) carry zeros */
static inline unsigned char gb_step_key(unsigned i, unsigned blk, unsigned len, const unsigned char *data)
{
	static const unsigned char sync[4] = { 0x5, 0xA, 0x3, 0xC };
	unsigned char clk = i & 1 ? 0 : 0x10;
	unsigned char nib;
	unsigned n16 = len / 16, k;
	if (i < GB_PREAMBLE) return clk | 0xF;
	k = i - GB_PREAMBLE;
	if (k < 4) nib = sync[k];
	else if (k < 12) {
		unsigned char hdr[4];
		hdr[0] = (unsigned char)blk; hdr[1] = (unsigned char)~blk; hdr[2] = (unsigned char)n16; hdr[3] = (unsigned char)~n16;
		nib = k & 1 ? hdr[(k - 4) / 2] & 15 : hdr[(k - 4) / 2] >> 4;
	} else {
		k -= 12;
		nib = k / 2 >= len ? 0 : k & 1 ? data[k / 2] & 15 : data[k / 2] >> 4;
	}
	return clk | nib;
}

#endif
