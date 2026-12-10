/* gcremote: AES for the SMB message signing.
 * libsmb2 signs every SMB 3 message with AES-CMAC and calls AES128_ECB_encrypt once per 16 bytes. Its own version
 * (aes_reference.c) sets the key up again at every call and works byte by byte, which on the console made signing the
 * slowest part of a file download. This file defines the same function with the table based AES of wolfCrypt, which is
 * linked anyway for SSH, and keeps the key set up from the last call. The linker takes this one and leaves libsmb2's
 * aes.o out, so the library is unchanged.
 * Copyright (C) 2026 gcremote contributors, GPL-3.0-or-later. */
#ifndef GCREMOTE_HOST
#include <stdint.h>
#include <string.h>
#include <stdatomic.h>
#include <wolfssl/wolfcrypt/settings.h>
#include <wolfssl/wolfcrypt/aes.h>

void AES128_ECB_encrypt(uint8_t *input, const uint8_t *key, uint8_t *output);

static atomic_flag cache_busy = ATOMIC_FLAG_INIT;
static Aes cache_aes;                 /* the key set up for cache_key, valid when cache_ok */
static uint8_t cache_key[16];
static int cache_ok;

void AES128_ECB_encrypt(uint8_t *input, const uint8_t *key, uint8_t *output)
{
	if (!atomic_flag_test_and_set(&cache_busy)) {       /* the SMB server is one thread: it always gets here, any other caller takes the plain way below */
		if (!cache_ok || memcmp(cache_key, key, 16)) {
			if (cache_ok) wc_AesFree(&cache_aes);
			cache_ok = 0;
			if (wc_AesInit(&cache_aes, NULL, INVALID_DEVID) == 0) {
				if (wc_AesSetKey(&cache_aes, key, 16, NULL, AES_ENCRYPTION) == 0) {
					memcpy(cache_key, key, 16);
					cache_ok = 1;
				} else wc_AesFree(&cache_aes);
			}
		}
		if (cache_ok) wc_AesEncryptDirect(&cache_aes, output, input);
		atomic_flag_clear(&cache_busy);
		if (cache_ok) return;
	}
	Aes aes;
	if (wc_AesInit(&aes, NULL, INVALID_DEVID) != 0) return;
	if (wc_AesSetKey(&aes, key, 16, NULL, AES_ENCRYPTION) == 0) wc_AesEncryptDirect(&aes, output, input);
	wc_AesFree(&aes);
}
#endif
