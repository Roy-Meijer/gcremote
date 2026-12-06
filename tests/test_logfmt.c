/* Unit tests for logfmt.c: sizes, speeds, times, hex and cartridge names. Built and run by tests/check_logfmt.sh. */
#include <stdio.h>
#include <string.h>
#include "logfmt.h"

static int failed, passed;
#define CHECK(c, ...) do { if (c) passed++; else { failed++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static void eq(const char *got, const char *want, int line)
{
	if (!strcmp(got, want)) passed++;
	else { failed++; printf("FAIL line %d: got \"%s\" want \"%s\"\n", line, got, want); }
}
#define SIZE(v, w) do { char b[24]; eq(fmt_size(b, v), w, __LINE__); } while (0)
#define SPEED(v, ms, w) do { char b[24]; eq(fmt_speed(b, v, ms), w, __LINE__); } while (0)
#define TIME(ms, w) do { char b[24]; eq(fmt_time(b, ms), w, __LINE__); } while (0)

int main(void)
{
	SIZE(0, "0 bytes"); SIZE(1, "1 bytes"); SIZE(512, "512 bytes"); SIZE(1023, "1023 bytes");
	SIZE(1024, "1 KiB"); SIZE(32 * 1024, "32 KiB"); SIZE(128 * 1024, "128 KiB"); SIZE(1536, "1.5 KiB");
	SIZE(1024 * 1024, "1 MiB"); SIZE(16ULL << 20, "16 MiB"); SIZE(1572864, "1.5 MiB"); SIZE((1ULL << 20) - 1, "1 MiB");
	SIZE(1023 * 1024, "1023 KiB"); SIZE(1023 * 1024 + 512, "1023.5 KiB");
	SIZE(1ULL << 30, "1 GiB"); SIZE(1503238554ULL, "1.4 GiB"); SIZE(15ULL << 30, "15 GiB"); SIZE(5ULL << 40, "5120 GiB");
	SPEED(870400, 1000, "850 KiB/s"); SPEED(1258291, 1000, "1.2 MiB/s"); SPEED(1000, 0, "976.6 KiB/s"); SPEED(500, 1000, "500 bytes/s"); SPEED(2048, 2000, "1 KiB/s");
	TIME(0, "0 ms"); TIME(812, "812 ms"); TIME(999, "999 ms"); TIME(1000, "1 s"); TIME(14500, "14 s"); TIME(59999, "59 s");
	TIME(60000, "1 min"); TIME(390000, "6 min 30 s"); TIME(3600000, "1 h"); TIME(3900000, "1 h 5 min"); TIME(3661000, "1 h 1 min");
	{
		char b[LOG_STAMP_LEN + 1];
		fmt_log_stamp(b, 86399); eq(b, "23:59:59 ", __LINE__);
		fmt_log_stamp(b, 86400); eq(b, "00:00:00 ", __LINE__);
		fmt_log_stamp(b, (time_t)-1); eq(b, "--:--:-- ", __LINE__);
	}
	{ char b[12]; eq(fmt_hex(b, 0x0F, 2), "0x0F", __LINE__); eq(fmt_hex(b, 0x1A2B3C4D, 8), "0x1A2B3C4D", __LINE__); eq(fmt_hex(b, 0xabc, 1), "0xABC", __LINE__); }
	{ /* GBA header: title at 0xA0 (12), code 0xAC (4), maker 0xB0 (2) */
		unsigned char h[0xC0]; char b[48];
		memset(h, 0, sizeof(h)); memcpy(h + 0xA0, "POKEMON EMER", 12); memcpy(h + 0xAC, "BPEE", 4); memcpy(h + 0xB0, "01", 2);
		eq(cart_name(b, h, 0), "POKEMON EMER [BPEE01]", __LINE__);
		memset(h, 0, sizeof(h)); memcpy(h + 0xA0, "A/B:C  ", 7); memcpy(h + 0xAC, "XXXX", 4); memcpy(h + 0xB0, "99", 2);
		eq(cart_name(b, h, 0), "A_B_C [XXXX99]", __LINE__);
		memset(h, 0, sizeof(h)); memcpy(h + 0xAC, "AAAA", 4); memcpy(h + 0xB0, "01", 2);
		eq(cart_name(b, h, 0), "Cartridge [AAAA01]", __LINE__);
	}
	{ /* Game Boy header from $0100: title at $0134 = index 0x34 */
		unsigned char h[0x50]; char b[48];
		memset(h, 0, sizeof(h)); memcpy(h + 0x34, "POKEMON RED", 11);
		eq(cart_name(b, h, 1), "POKEMON RED", __LINE__);
		memset(h, 0, sizeof(h)); memcpy(h + 0x34, "PM_CRYSTAL", 10); memcpy(h + 0x3F, "BYTE", 4); h[0x43] = 0xC0;
		eq(cart_name(b, h, 1), "PM_CRYSTAL [BYTE]", __LINE__);
		memset(h, 0, sizeof(h));
		eq(cart_name(b, h, 1), "Cartridge", __LINE__);
	}
	printf("%d passed, %d failed\n", passed, failed);
	return failed ? 1 : 0;
}
