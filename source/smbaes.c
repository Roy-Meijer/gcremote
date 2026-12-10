/* gcremote: AES for the SMB message signing.
 * libsmb2 signs every SMB 3 message with AES-CMAC and calls AES128_ECB_encrypt once per 16 bytes. Its own version
 * (aes_reference.c) sets the key up again at every call and works byte by byte, which on the console made signing the
 * slowest part of a file download. This file defines the same function and keeps the key set up from the last call.
 * wolfCrypt's AES (used for SSH) was tried first: it reads all 4 KB of its tables back into the cache before every
 * 16-byte block, a defence against cache timing, which made signing a 256 KB read take 42 ms. The table AES of
 * smbaes_core.h does the same refresh once every 16 blocks: signing takes about a third of the time.
 * The linker takes this function and leaves libsmb2's aes.o out, so the library is unchanged.
 * Copyright (C) 2026 gcremote contributors, GPL-3.0-or-later. */
#ifndef GCREMOTE_HOST
#include <stdint.h>
#include <string.h>
#include <stdatomic.h>

void AES128_ECB_encrypt(uint8_t *input, const uint8_t *key, uint8_t *output);

#include "smbaes_core.h"

static atomic_flag cache_busy = ATOMIC_FLAG_INIT;
static uint32_t cache_rk[44];         /* the round keys of cache_key, valid when cache_ok */
static uint8_t cache_key[16];
static int cache_ok;
static unsigned cache_n;
volatile uint32_t smbaes_sink;        /* keeps the table reads of smbaes_touch from being optimised away */

void AES128_ECB_encrypt(uint8_t *input, const uint8_t *key, uint8_t *output)
{
	if (!atomic_flag_test_and_set(&cache_busy)) {       /* the SMB server is one thread: it always gets here, any other caller takes the plain way below */
		if (!cache_ok || memcmp(cache_key, key, 16)) {
			smbaes_key(key, cache_rk);
			memcpy(cache_key, key, 16);
			cache_ok = 1;
		}
		if ((cache_n++ & 15) == 0) smbaes_sink ^= smbaes_touch();   /* the tables back in the cache every 16 blocks (wolfCrypt does it every block) */
		smbaes_encrypt(cache_rk, input, output);
		atomic_flag_clear(&cache_busy);
		return;
	}
	uint32_t rk[44];
	smbaes_key(key, rk);
	smbaes_sink ^= smbaes_touch();
	smbaes_encrypt(rk, input, output);
}
#endif
