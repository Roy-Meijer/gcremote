/* Prints the key stream of one block, made by the encoder of the console code (source/gbkeys.h).
 * usage: gbkeys_dump <block> < data   (the data is the block, a multiple of 16 bytes)
 *        gbkeys_dump seek <seq>       (the request for block seq; a save block is 32768 + n) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../source/gbkeys.h"

int main(int argc, char **argv)
{
	static unsigned char data[4096];
	if (argc > 2 && !strcmp(argv[1], "seek")) {
		unsigned seq = (unsigned)atoi(argv[2]);
		for (unsigned i = 0; i < gb_seek_steps(); i++) putchar(gb_seek_key(i, seq));
		return 0;
	}
	unsigned len = (unsigned)fread(data, 1, sizeof(data), stdin);
	unsigned blk = argc > 1 ? (unsigned)atoi(argv[1]) : 0;
	for (unsigned i = 0; i < gb_steps(len); i++) putchar(gb_step_key(i, blk, len, data));
	return 0;
}
