/*
 * ssh_port.c - random seed for wolfCrypt. The console has no hardware RNG, so the seed comes
 * from time base jitter around memory work plus network event times. Not a certified source.
 */
#include <string.h>
#include <gccore.h>
#include <ogc/timesupp.h>

static u32 pool[16];
static u32 pool_pos;
static volatile u32 sink[1024];

static u32 rotl(u32 x, int r) { return (x << r) | (x >> (32 - r)); }

void gcremote_entropy_add(u32 v)
{
	u32 i = pool_pos++ & 15;
	pool[i] = rotl(pool[i] ^ v, 7) * 0x9E3779B1u ^ pool[(i + 5) & 15];
}

static u32 jitter_sample(u32 salt)
{
	u64 t0 = gettime();
	u32 n = 16 + ((u32)t0 & 31), x = salt;
	for (u32 i = 0; i < n; i++) {
		u32 idx = (x * 2654435761u + i * 97) & 1023;
		x += sink[idx];
		sink[(idx + 511) & 1023] = x ^ (u32)t0;
	}
	u64 t1 = gettime();
	return (u32)(t1 - t0) ^ rotl((u32)t1, 13) ^ x;
}

int gcremote_rand_seed(unsigned char *output, unsigned int sz)
{
	for (unsigned int i = 0; i < sz; i++) {
		u32 acc = pool[i & 15] ^ i;
		for (int k = 0; k < 48; k++) acc = rotl(acc, 5) ^ jitter_sample(acc + k);
		gcremote_entropy_add(acc);
		output[i] = (u8)(acc ^ acc >> 8 ^ acc >> 16 ^ acc >> 24);
	}
	return 0;
}
