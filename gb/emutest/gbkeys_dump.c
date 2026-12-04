/* Prints the key stream of one block, made by the encoder of the console code (source/gbkeys.h).
 * usage: gbkeys_dump <block> < data   (the data is the block, a multiple of 16 bytes) */
#include <stdio.h>
#include <stdlib.h>
#include "../../source/gbkeys.h"

int main(int argc, char **argv)
{
	static unsigned char data[4096];
	unsigned len = (unsigned)fread(data, 1, sizeof(data), stdin);
	unsigned blk = argc > 1 ? (unsigned)atoi(argv[1]) : 0;
	for (unsigned i = 0; i < gb_steps(len); i++) putchar(gb_step_key(i, blk, len, data));
	return 0;
}
