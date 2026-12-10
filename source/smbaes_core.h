/* gcremote: a plain table based AES-128 encryption for the SMB message signing (smbaes.c); also built by the host test.
 * The tables are made at the first use, from the AES field arithmetic, instead of being typed in. The words are big
 * endian, which is the console's own order, so the tables are used without byte swapping.
 * Copyright (C) 2026 gcremote contributors, GPL-3.0-or-later. */
#ifndef SMBAES_CORE_H
#define SMBAES_CORE_H
#include <stdint.h>

static uint32_t smbaes_te[4][256];
static uint8_t smbaes_sbox[256];
static volatile int smbaes_ready;

static uint8_t smbaes_rotl8(uint8_t x, int n) { return (uint8_t)((x << n) | (x >> (8 - n))); }

/* idempotent: two threads making the tables at once write the same values */
static void smbaes_tables(void)
{
	uint8_t p = 1, q = 1;
	do {
		p = (uint8_t)(p ^ (p << 1) ^ ((p & 0x80) ? 0x1B : 0));          /* p * 3 */
		q ^= (uint8_t)(q << 1); q ^= (uint8_t)(q << 2); q ^= (uint8_t)(q << 4);
		if (q & 0x80) q ^= 0x09;                                          /* q / 3 */
		smbaes_sbox[p] = (uint8_t)(q ^ smbaes_rotl8(q, 1) ^ smbaes_rotl8(q, 2) ^ smbaes_rotl8(q, 3) ^ smbaes_rotl8(q, 4) ^ 0x63);
	} while (p != 1);
	smbaes_sbox[0] = 0x63;
	for (int i = 0; i < 256; i++) {
		uint32_t s = smbaes_sbox[i], s2 = ((s << 1) ^ ((s & 0x80) ? 0x1B : 0)) & 0xFF, s3 = s2 ^ s;
		uint32_t w = (s2 << 24) | (s << 16) | (s << 8) | s3;
		smbaes_te[0][i] = w;
		smbaes_te[1][i] = (w >> 8) | (w << 24);
		smbaes_te[2][i] = (w >> 16) | (w << 16);
		smbaes_te[3][i] = (w >> 24) | (w << 8);
	}
	smbaes_ready = 1;
}

static uint32_t smbaes_get32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void smbaes_put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

/* the 44 round key words of AES-128 */
static void smbaes_key(const uint8_t key[16], uint32_t rk[44])
{
	if (!smbaes_ready) smbaes_tables();
	uint8_t rcon = 1;
	for (int i = 0; i < 4; i++) rk[i] = smbaes_get32(key + 4 * i);
	for (int i = 4; i < 44; i++) {
		uint32_t t = rk[i - 1];
		if (i % 4 == 0) {
			t = ((uint32_t)smbaes_sbox[(t >> 16) & 0xFF] << 24) | ((uint32_t)smbaes_sbox[(t >> 8) & 0xFF] << 16) |
			    ((uint32_t)smbaes_sbox[t & 0xFF] << 8) | smbaes_sbox[t >> 24];
			t ^= (uint32_t)rcon << 24;
			rcon = (uint8_t)((rcon << 1) ^ ((rcon & 0x80) ? 0x1B : 0));
		}
		rk[i] = rk[i - 4] ^ t;
	}
}

/* reads every cache line of the tables, so the lookups that follow take the same time whatever their index */
static uint32_t smbaes_touch(void)
{
	uint32_t x = 0;
	for (int t = 0; t < 4; t++) for (int i = 0; i < 256; i += 8) x ^= ((volatile uint32_t *)smbaes_te[t])[i];
	for (int i = 0; i < 256; i += 32) x ^= ((volatile uint8_t *)smbaes_sbox)[i];
	return x;
}

static void smbaes_encrypt(const uint32_t rk[44], const uint8_t in[16], uint8_t out[16])
{
	const uint32_t *T0 = smbaes_te[0], *T1 = smbaes_te[1], *T2 = smbaes_te[2], *T3 = smbaes_te[3];
	uint32_t s0 = smbaes_get32(in) ^ rk[0], s1 = smbaes_get32(in + 4) ^ rk[1];
	uint32_t s2 = smbaes_get32(in + 8) ^ rk[2], s3 = smbaes_get32(in + 12) ^ rk[3], t0, t1, t2, t3;
	for (int r = 1; r < 10; r++) {
		const uint32_t *k = rk + 4 * r;
		t0 = T0[s0 >> 24] ^ T1[(s1 >> 16) & 0xFF] ^ T2[(s2 >> 8) & 0xFF] ^ T3[s3 & 0xFF] ^ k[0];
		t1 = T0[s1 >> 24] ^ T1[(s2 >> 16) & 0xFF] ^ T2[(s3 >> 8) & 0xFF] ^ T3[s0 & 0xFF] ^ k[1];
		t2 = T0[s2 >> 24] ^ T1[(s3 >> 16) & 0xFF] ^ T2[(s0 >> 8) & 0xFF] ^ T3[s1 & 0xFF] ^ k[2];
		t3 = T0[s3 >> 24] ^ T1[(s0 >> 16) & 0xFF] ^ T2[(s1 >> 8) & 0xFF] ^ T3[s2 & 0xFF] ^ k[3];
		s0 = t0; s1 = t1; s2 = t2; s3 = t3;
	}
	const uint8_t *S = smbaes_sbox;
	const uint32_t *k = rk + 40;
	smbaes_put32(out,      (((uint32_t)S[s0 >> 24] << 24) | ((uint32_t)S[(s1 >> 16) & 0xFF] << 16) | ((uint32_t)S[(s2 >> 8) & 0xFF] << 8) | S[s3 & 0xFF]) ^ k[0]);
	smbaes_put32(out + 4,  (((uint32_t)S[s1 >> 24] << 24) | ((uint32_t)S[(s2 >> 16) & 0xFF] << 16) | ((uint32_t)S[(s3 >> 8) & 0xFF] << 8) | S[s0 & 0xFF]) ^ k[1]);
	smbaes_put32(out + 8,  (((uint32_t)S[s2 >> 24] << 24) | ((uint32_t)S[(s3 >> 16) & 0xFF] << 16) | ((uint32_t)S[(s0 >> 8) & 0xFF] << 8) | S[s1 & 0xFF]) ^ k[2]);
	smbaes_put32(out + 12, (((uint32_t)S[s3 >> 24] << 24) | ((uint32_t)S[(s0 >> 16) & 0xFF] << 16) | ((uint32_t)S[(s1 >> 8) & 0xFF] << 8) | S[s2 & 0xFF]) ^ k[3]);
}
#endif
